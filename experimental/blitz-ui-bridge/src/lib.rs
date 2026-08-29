use anyrender::{PaintScene as _, ResourceId};
use anyrender_vello_hybrid::{ImageManager, VelloHybridScenePainter};
use blitz_dom::{DocumentConfig, LocalName, NodeId, QualName, ns, util::Color};
use blitz_html::{DocumentHtmlParser, HtmlDocument};
use blitz_net::Provider as BlitzNetProvider;
use blitz_paint::paint_scene;
use blitz_traits::{
    net::{NetHandler, NetProvider, Request},
    shell::{ColorScheme, Viewport},
};
use peniko::Fill;
use peniko::kurbo::Rect;
use rustc_hash::FxHashMap;
use std::ffi::c_char;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::sync::{
    Arc,
    atomic::{AtomicBool, Ordering},
};
use std::time::Instant;
use url::Url;
use vello_common::paint::ImageId;
use vello_hybrid::{
    RenderSettings, RenderSize, RenderTargetConfig, Renderer, Resources, Scene, TextureBindings,
};
use wgpu::{
    BufferDescriptor, BufferUsages, CommandEncoderDescriptor, Extent3d, Origin3d, PollType,
    TexelCopyBufferInfo, TexelCopyBufferLayout, TexelCopyTextureInfo, TextureAspect,
    TextureDescriptor, TextureDimension, TextureFormat, TextureUsages, TextureView,
    TextureViewDescriptor,
};
use wgpu_context::{BufferRenderer, BufferRendererConfig, WGPUContext};
use windows::Win32::Foundation::{CloseHandle, HANDLE};
use windows::Win32::Graphics::Direct3D12::{
    D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_FENCE_FLAG_SHARED,
    D3D12_HEAP_FLAG_SHARED, D3D12_HEAP_PROPERTIES, D3D12_HEAP_TYPE_DEFAULT,
    D3D12_MEMORY_POOL_UNKNOWN, D3D12_RESOURCE_BARRIER, D3D12_RESOURCE_BARRIER_0,
    D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_BARRIER_FLAG_NONE,
    D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, D3D12_RESOURCE_DESC,
    D3D12_RESOURCE_DIMENSION_TEXTURE2D, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
    D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE,
    D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATES, D3D12_RESOURCE_TRANSITION_BARRIER,
    D3D12_TEXTURE_LAYOUT_UNKNOWN, ID3D12CommandAllocator, ID3D12CommandList, ID3D12CommandQueue,
    ID3D12Device, ID3D12Fence, ID3D12GraphicsCommandList, ID3D12PipelineState, ID3D12Resource,
};
use windows::Win32::Graphics::Dxgi::Common::{DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_SAMPLE_DESC};
use windows::core::{Interface, PCWSTR};

struct RuntimeNetProvider {
    provider: Arc<BlitzNetProvider>,
    runtime: tokio::runtime::Handle,
}

impl NetProvider for RuntimeNetProvider {
    fn fetch(&self, document_id: usize, request: Request, handler: Box<dyn NetHandler>) {
        let _runtime_guard = self.runtime.enter();
        self.provider.fetch(document_id, request, handler);
    }
}

pub struct Bridge {
    width: u32,
    height: u32,
    document: HtmlDocument,
    net_runtime: Option<tokio::runtime::Runtime>,
    net_provider: Arc<BlitzNetProvider>,
    net_wake: Arc<AtomicBool>,
    network_settle_frames: u8,
    dirty: bool,
    dynamic_nodes: FxHashMap<u64, NodeId>,
    next_dynamic_handle: u64,
    buffer_renderer: BufferRenderer,
    renderer: Renderer,
    resources: Resources,
    scene: Scene,
    image_cache: FxHashMap<u64, ImageId>,
    custom_textures: FxHashMap<ResourceId, TextureView>,
    target: Option<wgpu::Texture>,
    target_view: Option<TextureView>,
    shared_handle: HANDLE,
    shared_fence_handle: HANDLE,
    fence: ID3D12Fence,
    raw_device: ID3D12Device,
    raw_queue: ID3D12CommandQueue,
    fence_value: u64,
    common_state: bool,
    transition_objects: Vec<(
        ID3D12CommandAllocator,
        ID3D12GraphicsCommandList,
        ID3D12CommandList,
    )>,
    _resource: ID3D12Resource,
}

impl Drop for Bridge {
    fn drop(&mut self) {
        if let Some(runtime) = self.net_runtime.take() {
            runtime.shutdown_background();
        }
        unsafe {
            let _ = CloseHandle(self.shared_handle);
            let _ = CloseHandle(self.shared_fence_handle);
        }
    }
}

fn create_bridge(html: &str, css: &str, width: u32, height: u32) -> Bridge {
    assert!(width > 0 && height > 0 && width <= u16::MAX as u32 && height <= u16::MAX as u32);
    let html = html.replacen("</head>", &format!("<style>{css}</style></head>"), 1);
    let base_url = std::env::var("MYSTRAL_BLITZ_UI_BASE_URL")
        .unwrap_or_else(|_| "file:///blitz-ui-bridge/".to_string());
    let base_url = Url::parse(&base_url).expect("valid Blitz UI base URL");
    let net_runtime = tokio::runtime::Builder::new_multi_thread()
        .worker_threads(2)
        .thread_name("blitz-ui-net")
        .enable_all()
        .build()
        .expect("Blitz UI network runtime");
    let net_wake = Arc::new(AtomicBool::new(false));
    let wake_flag = net_wake.clone();
    let net_provider = Arc::new(BlitzNetProvider::new(Some(Arc::new(move |_| {
        wake_flag.store(true, Ordering::Release);
    }))));
    let document_net_provider = Arc::new(RuntimeNetProvider {
        provider: net_provider.clone(),
        runtime: net_runtime.handle().clone(),
    });
    let document = {
        let _runtime_guard = net_runtime.enter();
        let mut document = HtmlDocument::from_html(
            &html,
            DocumentConfig {
                base_url: Some(base_url.to_string()),
                net_provider: Some(document_net_provider),
                viewport: Some(Viewport::new(width, height, 1.0, ColorScheme::Dark)),
                ..Default::default()
            },
        );
        document.resolve(0.0);
        document.as_mut().resolve(0.0);
        document
    };

    let mut context = WGPUContext::new();
    let buffer_renderer =
        pollster::block_on(context.create_buffer_renderer(BufferRendererConfig {
            width,
            height,
            usage: TextureUsages::RENDER_ATTACHMENT,
        }))
        .expect("D3D12 WGPU device");
    assert_eq!(
        buffer_renderer.device_handle.adapter.get_info().backend,
        wgpu::Backend::Dx12,
        "D3D12 backend required"
    );

    let hal_device = unsafe {
        buffer_renderer
            .device()
            .as_hal::<wgpu_hal::api::Dx12>()
            .expect("WGPU D3D12 HAL device")
    };
    let raw_device = hal_device.raw_device().clone();
    let heap = D3D12_HEAP_PROPERTIES {
        Type: D3D12_HEAP_TYPE_DEFAULT,
        CPUPageProperty: D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
        MemoryPoolPreference: D3D12_MEMORY_POOL_UNKNOWN,
        CreationNodeMask: 1,
        VisibleNodeMask: 1,
    };
    let resource_desc = D3D12_RESOURCE_DESC {
        Dimension: D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        Alignment: 0,
        Width: width as u64,
        Height: height,
        DepthOrArraySize: 1,
        MipLevels: 1,
        Format: DXGI_FORMAT_R8G8B8A8_UNORM,
        SampleDesc: DXGI_SAMPLE_DESC {
            Count: 1,
            Quality: 0,
        },
        Layout: D3D12_TEXTURE_LAYOUT_UNKNOWN,
        Flags: D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
    };
    let mut resource = None;
    unsafe {
        raw_device
            .CreateCommittedResource(
                &heap,
                D3D12_HEAP_FLAG_SHARED,
                &resource_desc,
                D3D12_RESOURCE_STATE_COMMON,
                None,
                &mut resource,
            )
            .expect("shared D3D12 UI texture");
    }
    let resource: ID3D12Resource = resource.expect("D3D12 UI resource");
    let shared_handle = unsafe {
        raw_device
            .CreateSharedHandle(&resource, None, 0x10000000, PCWSTR::null())
            .expect("D3D12 UI shared handle")
    };
    let fence = unsafe {
        raw_device
            .CreateFence(0, D3D12_FENCE_FLAG_SHARED)
            .expect("D3D12 shared UI fence")
    };
    let shared_fence_handle = unsafe {
        raw_device
            .CreateSharedHandle(&fence, None, 0x10000000, PCWSTR::null())
            .expect("D3D12 UI fence handle")
    };
    let hal_queue = unsafe {
        buffer_renderer
            .queue()
            .as_hal::<wgpu_hal::api::Dx12>()
            .expect("WGPU D3D12 HAL queue")
    };
    let raw_queue = hal_queue.as_raw().clone();

    let descriptor = TextureDescriptor {
        label: Some("Blitz shared UI texture"),
        size: Extent3d {
            width,
            height,
            depth_or_array_layers: 1,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: TextureDimension::D2,
        format: TextureFormat::Rgba8Unorm,
        usage: TextureUsages::RENDER_ATTACHMENT
            | TextureUsages::TEXTURE_BINDING
            | TextureUsages::COPY_SRC,
        view_formats: &[],
    };
    let hal_texture = unsafe {
        wgpu_hal::dx12::Device::texture_from_raw(
            resource.clone(),
            TextureFormat::Rgba8Unorm,
            TextureDimension::D2,
            descriptor.size,
            1,
            1,
        )
    };
    let target = unsafe {
        buffer_renderer
            .device()
            .create_texture_from_hal::<wgpu_hal::api::Dx12>(hal_texture, &descriptor)
    };
    let target_view = target.create_view(&TextureViewDescriptor::default());
    let renderer = Renderer::new(
        buffer_renderer.device(),
        &RenderTargetConfig {
            format: TextureFormat::Rgba8Unorm,
            width,
            height,
        },
    );

    Bridge {
        width,
        height,
        document,
        net_runtime: Some(net_runtime),
        net_provider,
        net_wake,
        network_settle_frames: 0,
        dirty: false,
        dynamic_nodes: FxHashMap::default(),
        next_dynamic_handle: 1,
        buffer_renderer,
        renderer,
        resources: Resources::new(),
        scene: Scene::new_with(width as u16, height as u16, RenderSettings::default()),
        image_cache: FxHashMap::default(),
        custom_textures: FxHashMap::default(),
        target: Some(target),
        target_view: Some(target_view),
        shared_handle,
        shared_fence_handle,
        fence,
        raw_device,
        raw_queue,
        fence_value: 0,
        common_state: false,
        transition_objects: Vec::new(),
        _resource: resource,
    }
}

impl Bridge {
    fn resolve_if_dirty(&mut self) {
        if self.dirty {
            let runtime = self
                .net_runtime
                .as_ref()
                .expect("live Blitz UI network runtime")
                .handle()
                .clone();
            let _runtime_guard = runtime.enter();
            self.document.as_mut().resolve(0.0);
            self.dirty = false;
        }
    }

    fn poll_resources(&mut self) -> bool {
        let notified = self.net_wake.swap(false, Ordering::AcqRel);
        if notified || self.net_provider.count() > 0 {
            self.network_settle_frames = 3;
        }
        self.document.as_mut().handle_messages();
        if self.network_settle_frames == 0 {
            return false;
        }
        self.network_settle_frames -= 1;
        self.dirty = true;
        self.resolve_if_dirty();
        true
    }

    fn get_bounds_by_id(&mut self, id: &str) -> Option<[f64; 4]> {
        self.resolve_if_dirty();
        let node_id = self.document.as_mut().get_element_by_id(id)?;
        let bounds = self.document.as_mut().get_client_bounding_rect(node_id)?;
        Some([bounds.x, bounds.y, bounds.width, bounds.height])
    }

    fn elements_from_point(&mut self, x: f32, y: f32) -> String {
        self.resolve_if_dirty();
        let body_background = self
            .document
            .as_ref()
            .find_body_node()
            .and_then(|node| node.primary_styles())
            .map(|style| {
                format!(
                    "{:?};images={:?}",
                    style.get_background().background_color,
                    style.get_background().background_image
                )
            })
            .unwrap_or_else(|| "unresolved".to_string());
        let hit_stack = self
            .document
            .as_ref()
            .elements_from_point(x, y)
            .into_iter()
            .filter_map(|node_id| {
                let node = self.document.as_ref().get_node(node_id)?;
                let element = node.element_data()?;
                let id = element.attr(LocalName::from("id")).unwrap_or_default();
                let class_name = element.attr(LocalName::from("class")).unwrap_or_default();
                let background = node
                    .primary_styles()
                    .map(|style| format!("{:?}", style.get_background().background_color))
                    .unwrap_or_else(|| "unresolved".to_string());
                Some(format!(
                    "{}#{}.{}[background={}]",
                    element.name.local, id, class_name, background
                ))
            })
            .collect::<Vec<_>>()
            .join(" > ");

        let mut pending = vec![self.document.as_ref().root_node().id];
        let mut node_ids = Vec::new();
        while let Some(node_id) = pending.pop() {
            let Some(node) = self.document.as_ref().get_node(node_id) else {
                continue;
            };
            pending.extend(node.children.iter().copied());
            if node.is_element() {
                node_ids.push(node_id);
            }
        }
        let mut covering_backgrounds = Vec::new();
        for node_id in node_ids {
            let Some(bounds) = self.document.as_mut().get_client_bounding_rect(node_id) else {
                continue;
            };
            if (x as f64) < bounds.x
                || (y as f64) < bounds.y
                || (x as f64) > bounds.x + bounds.width
                || (y as f64) > bounds.y + bounds.height
            {
                continue;
            }
            let Some(node) = self.document.as_ref().get_node(node_id) else {
                continue;
            };
            let Some(element) = node.element_data() else {
                continue;
            };
            let Some(style) = node.primary_styles() else {
                continue;
            };
            let color = format!("{:?}", style.get_background().background_color);
            let images = format!("{:?}", style.get_background().background_image);
            if color.contains("alpha: 0.0") && images.contains("[none]") {
                continue;
            }
            covering_backgrounds.push(format!(
                "{}#{}.{}[x={:.0},y={:.0},w={:.0},h={:.0};color={};images={}]",
                element.name.local,
                element.attr(LocalName::from("id")).unwrap_or_default(),
                element.attr(LocalName::from("class")).unwrap_or_default(),
                bounds.x,
                bounds.y,
                bounds.width,
                bounds.height,
                color,
                images
            ));
        }
        format!(
            "body[background={body_background}] | hit={hit_stack} | covering={}",
            covering_backgrounds.join(" > ")
        )
    }

    fn create_element(&mut self, tag_name: &str) -> u64 {
        let node_id = {
            let mut mutator = self.document.as_mut().mutate();
            mutator.create_element(
                QualName::new(None, ns!(html), LocalName::from(tag_name)),
                Vec::new(),
            )
        };
        let handle = self.next_dynamic_handle;
        self.next_dynamic_handle += 1;
        self.dynamic_nodes.insert(handle, node_id);
        handle
    }

    fn create_text_node(&mut self, text: &str) -> u64 {
        let node_id = {
            let mut mutator = self.document.as_mut().mutate();
            mutator.create_text_node(text)
        };
        let handle = self.next_dynamic_handle;
        self.next_dynamic_handle += 1;
        self.dynamic_nodes.insert(handle, node_id);
        handle
    }

    fn set_text_node(&mut self, handle: u64, text: &str) -> bool {
        let Some(node_id) = self.dynamic_nodes.get(&handle).copied() else {
            return false;
        };
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.set_node_text(node_id, text);
        }
        self.dirty = true;
        true
    }

    fn append_node(&mut self, parent_handle: u64, child_handle: u64) -> bool {
        let Some(parent) = self.dynamic_nodes.get(&parent_handle).copied() else {
            return false;
        };
        let Some(child) = self.dynamic_nodes.get(&child_handle).copied() else {
            return false;
        };
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.append_children(parent, &[child]);
        }
        self.dirty = true;
        true
    }

    fn append_node_by_id(&mut self, parent_id: &str, child_handle: u64) -> bool {
        let Some(parent) = self.document.as_mut().get_element_by_id(parent_id) else {
            return false;
        };
        let Some(child) = self.dynamic_nodes.get(&child_handle).copied() else {
            return false;
        };
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.append_children(parent, &[child]);
        }
        self.dirty = true;
        true
    }

    fn append_node_by_tag(&mut self, parent_tag: &str, child_handle: u64) -> bool {
        let Some(child) = self.dynamic_nodes.get(&child_handle).copied() else {
            return false;
        };
        let parent = match parent_tag.to_ascii_lowercase().as_str() {
            "head" => self.document.as_ref().find_head_node(),
            "body" => self.document.as_ref().find_body_node(),
            _ => None,
        };
        let Some(parent) = parent else {
            return false;
        };
        let parent = parent.id;
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.append_children(parent, &[child]);
        }
        self.dirty = true;
        true
    }

    fn insert_node_before(&mut self, child_handle: u64, reference_handle: u64) -> bool {
        let Some(child) = self.dynamic_nodes.get(&child_handle).copied() else {
            return false;
        };
        let Some(reference) = self.dynamic_nodes.get(&reference_handle).copied() else {
            return false;
        };
        if self
            .document
            .as_ref()
            .get_node(reference)
            .and_then(|node| node.parent)
            .is_none()
        {
            return false;
        }
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.insert_nodes_before(reference, &[child]);
        }
        self.dirty = true;
        true
    }

    fn set_node_attribute(&mut self, handle: u64, name: &str, value: &str) -> bool {
        let Some(node_id) = self.dynamic_nodes.get(&handle).copied() else {
            return false;
        };
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.set_attribute(
                node_id,
                QualName::new(None, ns!(), LocalName::from(name)),
                value,
            );
        }
        self.dirty = true;
        true
    }

    fn set_node_inner_html(&mut self, handle: u64, html: &str) -> bool {
        let Some(node_id) = self.dynamic_nodes.get(&handle).copied() else {
            return false;
        };
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.remove_and_drop_all_children(node_id);
            DocumentHtmlParser::parse_inner_html_into_mutator(&mut mutator, node_id, html);
        }
        self.dirty = true;
        true
    }

    fn set_node_style(&mut self, handle: u64, name: &str, value: &str) -> bool {
        let Some(node_id) = self.dynamic_nodes.get(&handle).copied() else {
            return false;
        };
        self.document
            .as_mut()
            .set_style_property(node_id, name, value);
        self.dirty = true;
        true
    }

    fn set_node_text(&mut self, handle: u64, text: &str) -> bool {
        let Some(node_id) = self.dynamic_nodes.get(&handle).copied() else {
            return false;
        };
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.remove_and_drop_all_children(node_id);
            let text_id = mutator.create_text_node(text);
            mutator.append_children(node_id, &[text_id]);
        }
        self.dirty = true;
        true
    }

    fn remove_node(&mut self, handle: u64) -> bool {
        let Some(node_id) = self.dynamic_nodes.remove(&handle) else {
            return false;
        };
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.remove_and_drop_node(node_id);
        }
        self.dirty = true;
        true
    }

    fn set_text_by_id(&mut self, id: &str, text: &str) -> bool {
        let Some(element_id) = self.document.as_mut().get_element_by_id(id) else {
            return false;
        };
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.remove_and_drop_all_children(element_id);
            let text_id = mutator.create_text_node(text);
            mutator.append_children(element_id, &[text_id]);
        }
        self.dirty = true;
        true
    }

    fn set_attribute_by_id(&mut self, id: &str, name: &str, value: &str) -> bool {
        let Some(element_id) = self.document.as_mut().get_element_by_id(id) else {
            return false;
        };
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.set_attribute(
                element_id,
                QualName::new(None, ns!(), LocalName::from(name)),
                value,
            );
        }
        self.dirty = true;
        true
    }

    fn set_inner_html_by_id(&mut self, id: &str, html: &str) -> bool {
        let Some(element_id) = self.document.as_mut().get_element_by_id(id) else {
            return false;
        };
        {
            let mut mutator = self.document.as_mut().mutate();
            mutator.remove_and_drop_all_children(element_id);
            DocumentHtmlParser::parse_inner_html_into_mutator(&mut mutator, element_id, html);
        }
        self.dirty = true;
        true
    }

    fn set_style_by_id(&mut self, id: &str, name: &str, value: &str) -> bool {
        let Some(element_id) = self.document.as_mut().get_element_by_id(id) else {
            return false;
        };
        self.document
            .as_mut()
            .set_style_property(element_id, name, value);
        self.dirty = true;
        true
    }

    fn import_target(&self) -> (wgpu::Texture, TextureView) {
        let descriptor = TextureDescriptor {
            label: Some("Blitz shared UI texture"),
            size: Extent3d {
                width: self.width,
                height: self.height,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: TextureDimension::D2,
            format: TextureFormat::Rgba8Unorm,
            usage: TextureUsages::RENDER_ATTACHMENT
                | TextureUsages::TEXTURE_BINDING
                | TextureUsages::COPY_SRC,
            view_formats: &[],
        };
        let hal_texture = unsafe {
            wgpu_hal::dx12::Device::texture_from_raw(
                self._resource.clone(),
                TextureFormat::Rgba8Unorm,
                TextureDimension::D2,
                descriptor.size,
                1,
                1,
            )
        };
        let target = unsafe {
            self.buffer_renderer
                .device()
                .create_texture_from_hal::<wgpu_hal::api::Dx12>(hal_texture, &descriptor)
        };
        let view = target.create_view(&TextureViewDescriptor::default());
        (target, view)
    }

    fn transition(&mut self, before: D3D12_RESOURCE_STATES, after: D3D12_RESOURCE_STATES) {
        unsafe {
            let allocator: ID3D12CommandAllocator = self
                .raw_device
                .CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT)
                .expect("D3D12 transition allocator");
            let list: ID3D12GraphicsCommandList = self
                .raw_device
                .CreateCommandList(
                    0,
                    D3D12_COMMAND_LIST_TYPE_DIRECT,
                    &allocator,
                    None::<&ID3D12PipelineState>,
                )
                .expect("D3D12 transition list");
            let barrier = D3D12_RESOURCE_BARRIER {
                Type: D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                Flags: D3D12_RESOURCE_BARRIER_FLAG_NONE,
                Anonymous: D3D12_RESOURCE_BARRIER_0 {
                    Transition: std::mem::ManuallyDrop::new(D3D12_RESOURCE_TRANSITION_BARRIER {
                        pResource: std::mem::ManuallyDrop::new(Some(self._resource.clone())),
                        Subresource: D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                        StateBefore: before,
                        StateAfter: after,
                    }),
                },
            };
            list.ResourceBarrier(&[barrier]);
            list.Close().expect("close D3D12 transition list");
            let command_list: ID3D12CommandList = list.cast().expect("D3D12 command list");
            self.raw_queue
                .ExecuteCommandLists(&[Some(command_list.clone())]);
            self.transition_objects
                .push((allocator, list, command_list));
        }
    }

    fn render(&mut self) -> f64 {
        self.resolve_if_dirty();
        if self.common_state {
            self.transition(
                D3D12_RESOURCE_STATE_COMMON,
                D3D12_RESOURCE_STATE_RENDER_TARGET,
            );
            self.common_state = false;
        }
        if self.target.is_none() {
            let (target, view) = self.import_target();
            self.target = Some(target);
            self.target_view = Some(view);
        }
        self.scene.reset();
        let mut encoder =
            self.buffer_renderer
                .device()
                .create_command_encoder(&CommandEncoderDescriptor {
                    label: Some("Blitz UI bridge"),
                });
        {
            let image_manager = ImageManager::new(
                &mut self.renderer,
                &mut self.resources,
                self.buffer_renderer.device(),
                self.buffer_renderer.queue(),
                &mut encoder,
                &mut self.image_cache,
            );
            let mut painter = VelloHybridScenePainter::new(
                &mut self.scene,
                image_manager,
                &mut self.custom_textures,
                &self.buffer_renderer.device_handle,
            );
            painter.fill(
                Fill::NonZero,
                Default::default(),
                Color::TRANSPARENT,
                Default::default(),
                &Rect::new(0.0, 0.0, self.width as f64, self.height as f64),
            );
            paint_scene(
                &mut painter,
                self.document.as_mut(),
                1.0,
                self.width,
                self.height,
                0,
                0,
            );
        }

        let start = Instant::now();
        self.renderer
            .render(
                &self.scene,
                &mut self.resources,
                self.buffer_renderer.device(),
                self.buffer_renderer.queue(),
                &mut encoder,
                &RenderSize {
                    width: self.width,
                    height: self.height,
                },
                self.target_view.as_ref().expect("shared UI target view"),
                &TextureBindings::new(),
            )
            .expect("render shared UI texture");
        let debug_pixel = std::env::var_os("MYSTRAL_BLITZ_UI_DEBUG_PIXEL").map(|_| {
            let buffer = self
                .buffer_renderer
                .device()
                .create_buffer(&BufferDescriptor {
                    label: Some("Blitz UI debug pixel"),
                    size: 256,
                    usage: BufferUsages::COPY_DST | BufferUsages::MAP_READ,
                    mapped_at_creation: false,
                });
            encoder.copy_texture_to_buffer(
                TexelCopyTextureInfo {
                    texture: self.target.as_ref().expect("shared UI target"),
                    mip_level: 0,
                    origin: Origin3d {
                        x: self.width / 2,
                        y: self.height / 2,
                        z: 0,
                    },
                    aspect: TextureAspect::All,
                },
                TexelCopyBufferInfo {
                    buffer: &buffer,
                    layout: TexelCopyBufferLayout {
                        offset: 0,
                        bytes_per_row: Some(256),
                        rows_per_image: Some(1),
                    },
                },
                Extent3d {
                    width: 1,
                    height: 1,
                    depth_or_array_layers: 1,
                },
            );
            buffer
        });
        self.buffer_renderer.queue().submit([encoder.finish()]);
        self.buffer_renderer
            .device()
            .poll(PollType::wait_indefinitely())
            .expect("wait for shared UI render");
        let debug_pixel_enabled = debug_pixel.is_some();
        if let Some(buffer) = debug_pixel {
            let slice = buffer.slice(..);
            let (sender, receiver) = std::sync::mpsc::channel();
            slice.map_async(wgpu::MapMode::Read, move |result| {
                let _ = sender.send(result);
            });
            self.buffer_renderer
                .device()
                .poll(PollType::wait_indefinitely())
                .expect("map Blitz UI debug pixel");
            if receiver.recv().is_ok_and(|result| result.is_ok()) {
                let bytes = slice.get_mapped_range();
                eprintln!(
                    "[BlitzUI] Debug pixel {},{}={},{},{},{}",
                    self.width / 2,
                    self.height / 2,
                    bytes[0],
                    bytes[1],
                    bytes[2],
                    bytes[3]
                );
                drop(bytes);
                buffer.unmap();
            }
        }
        self.transition(
            if debug_pixel_enabled {
                D3D12_RESOURCE_STATE_COPY_SOURCE
            } else {
                D3D12_RESOURCE_STATE_RENDER_TARGET
            },
            D3D12_RESOURCE_STATE_COMMON,
        );
        self.common_state = true;
        self.fence_value += 1;
        unsafe {
            self.raw_queue
                .Signal(&self.fence, self.fence_value)
                .expect("signal shared UI fence");
        }
        start.elapsed().as_secs_f64() * 1000.0
    }
}

/// Creates a process-owned UI renderer.
///
/// # Safety
///
/// `html` and `css` must each reference readable memory for their supplied
/// lengths and contain valid UTF-8. The returned pointer must only be passed to
/// this bridge's functions.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_create(
    html: *const c_char,
    html_len: usize,
    css: *const c_char,
    css_len: usize,
    width: u32,
    height: u32,
) -> *mut Bridge {
    let result = catch_unwind(AssertUnwindSafe(|| {
        let html = unsafe { std::slice::from_raw_parts(html.cast::<u8>(), html_len) };
        let css = unsafe { std::slice::from_raw_parts(css.cast::<u8>(), css_len) };
        create_bridge(
            std::str::from_utf8(html).expect("UTF-8 HTML"),
            std::str::from_utf8(css).expect("UTF-8 CSS"),
            width,
            height,
        )
    }));
    result
        .map(|bridge| Box::into_raw(Box::new(bridge)))
        .unwrap_or(std::ptr::null_mut())
}

/// Returns the shared D3D12 texture's NT handle.
///
/// # Safety
///
/// `bridge` must be null or a live pointer returned by `blitz_ui_create`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_shared_handle(bridge: *const Bridge) -> isize {
    if bridge.is_null() {
        return 0;
    }
    unsafe { (*bridge).shared_handle.0 as isize }
}

/// Returns the shared D3D12 fence's NT handle.
///
/// # Safety
///
/// `bridge` must be null or a live pointer returned by `blitz_ui_create`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_fence_handle(bridge: *const Bridge) -> isize {
    if bridge.is_null() {
        return 0;
    }
    unsafe { (*bridge).shared_fence_handle.0 as isize }
}

/// Returns the fence value signaled by the latest completed UI submission.
///
/// # Safety
///
/// `bridge` must be null or a live pointer returned by `blitz_ui_create`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_fence_value(bridge: *const Bridge) -> u64 {
    if bridge.is_null() {
        return 0;
    }
    unsafe { (*bridge).fence_value }
}

/// Writes `[x, y, width, height]` viewport coordinates for an element ID.
///
/// # Safety
///
/// `bridge` must be live. `id` must reference readable UTF-8 memory for its
/// supplied length, and `output` must reference four writable `f64` values.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_get_bounds_by_id(
    bridge: *mut Bridge,
    id: *const c_char,
    id_len: usize,
    output: *mut f64,
) -> bool {
    if bridge.is_null() || id.is_null() || output.is_null() {
        return false;
    }
    let id = unsafe { std::slice::from_raw_parts(id.cast::<u8>(), id_len) };
    let Ok(id) = std::str::from_utf8(id) else {
        return false;
    };
    let Some(bounds) = (unsafe { (*bridge).get_bounds_by_id(id) }) else {
        return false;
    };
    unsafe { std::ptr::copy_nonoverlapping(bounds.as_ptr(), output, bounds.len()) };
    true
}

/// Writes the hit-tested element ancestry at the supplied viewport point.
///
/// Returns the full UTF-8 byte length, excluding the null terminator. Output is
/// truncated when `output_capacity` is too small.
///
/// # Safety
///
/// `bridge` must be live. When non-null, `output` must reference writable memory
/// for `output_capacity` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_elements_from_point(
    bridge: *mut Bridge,
    x: f32,
    y: f32,
    output: *mut c_char,
    output_capacity: usize,
) -> usize {
    if bridge.is_null() {
        return 0;
    }
    let value = unsafe { (*bridge).elements_from_point(x, y) };
    let bytes = value.as_bytes();
    if !output.is_null() && output_capacity > 0 {
        let copied = bytes.len().min(output_capacity - 1);
        unsafe {
            std::ptr::copy_nonoverlapping(bytes.as_ptr(), output.cast::<u8>(), copied);
            *output.add(copied) = 0;
        }
    }
    bytes.len()
}

/// Creates a detached HTML element and returns its bridge-local handle.
///
/// # Safety
///
/// `bridge` must be a live pointer returned by `blitz_ui_create`. `tag_name`
/// must reference readable UTF-8 memory for `tag_name_len` bytes. The caller
/// must provide exclusive bridge access for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_create_element(
    bridge: *mut Bridge,
    tag_name: *const c_char,
    tag_name_len: usize,
) -> u64 {
    if bridge.is_null() || tag_name.is_null() {
        return 0;
    }
    let tag_name = unsafe { std::slice::from_raw_parts(tag_name.cast::<u8>(), tag_name_len) };
    let Ok(tag_name) = std::str::from_utf8(tag_name) else {
        return 0;
    };
    unsafe { (*bridge).create_element(tag_name) }
}

/// Creates a detached text node and returns its bridge-local handle.
///
/// # Safety
///
/// `bridge` must be live and `text` must reference readable UTF-8 memory.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_create_text_node(
    bridge: *mut Bridge,
    text: *const c_char,
    text_len: usize,
) -> u64 {
    if bridge.is_null() || text.is_null() {
        return 0;
    }
    let text = unsafe { std::slice::from_raw_parts(text.cast::<u8>(), text_len) };
    let Ok(text) = std::str::from_utf8(text) else {
        return 0;
    };
    unsafe { (*bridge).create_text_node(text) }
}

/// Appends one bridge-created node to another bridge-created parent.
///
/// # Safety
///
/// `bridge` must be live and both handles must come from this bridge.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_append_node(
    bridge: *mut Bridge,
    parent_handle: u64,
    child_handle: u64,
) -> bool {
    if bridge.is_null() {
        return false;
    }
    unsafe { (*bridge).append_node(parent_handle, child_handle) }
}

/// Appends a bridge-created node to an existing parent selected by DOM ID.
///
/// # Safety
///
/// `bridge` must be live, `parent_id` must reference readable UTF-8 memory for
/// its supplied length, and `child_handle` must come from this bridge.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_append_node_by_id(
    bridge: *mut Bridge,
    parent_id: *const c_char,
    parent_id_len: usize,
    child_handle: u64,
) -> bool {
    if bridge.is_null() || parent_id.is_null() {
        return false;
    }
    let parent_id = unsafe { std::slice::from_raw_parts(parent_id.cast::<u8>(), parent_id_len) };
    let Ok(parent_id) = std::str::from_utf8(parent_id) else {
        return false;
    };
    unsafe { (*bridge).append_node_by_id(parent_id, child_handle) }
}

/// Appends a bridge-created node to the document's `head` or `body` element.
///
/// # Safety
///
/// `bridge` must be live, `parent_tag` must reference readable UTF-8 memory for
/// its supplied length, and `child_handle` must come from this bridge.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_append_node_by_tag(
    bridge: *mut Bridge,
    parent_tag: *const c_char,
    parent_tag_len: usize,
    child_handle: u64,
) -> bool {
    if bridge.is_null() || parent_tag.is_null() {
        return false;
    }
    let parent_tag = unsafe { std::slice::from_raw_parts(parent_tag.cast::<u8>(), parent_tag_len) };
    let Ok(parent_tag) = std::str::from_utf8(parent_tag) else {
        return false;
    };
    unsafe { (*bridge).append_node_by_tag(parent_tag, child_handle) }
}

/// Inserts one bridge-created node before another.
///
/// # Safety
///
/// `bridge` must be live and both handles must come from this bridge.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_insert_node_before(
    bridge: *mut Bridge,
    child_handle: u64,
    reference_handle: u64,
) -> bool {
    if bridge.is_null() {
        return false;
    }
    unsafe { (*bridge).insert_node_before(child_handle, reference_handle) }
}

/// Sets an attribute on a bridge-created node.
///
/// # Safety
///
/// `bridge` and `handle` must be live. `name` and `value` must reference
/// readable UTF-8 memory for their supplied lengths.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_set_node_attribute(
    bridge: *mut Bridge,
    handle: u64,
    name: *const c_char,
    name_len: usize,
    value: *const c_char,
    value_len: usize,
) -> bool {
    if bridge.is_null() || name.is_null() || value.is_null() {
        return false;
    }
    let name = unsafe { std::slice::from_raw_parts(name.cast::<u8>(), name_len) };
    let value = unsafe { std::slice::from_raw_parts(value.cast::<u8>(), value_len) };
    let (Ok(name), Ok(value)) = (std::str::from_utf8(name), std::str::from_utf8(value)) else {
        return false;
    };
    unsafe { (*bridge).set_node_attribute(handle, name, value) }
}

/// Replaces parsed HTML content on a bridge-created node.
///
/// # Safety
///
/// `bridge` and `handle` must be live. `html` must reference readable UTF-8
/// memory for `html_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_set_node_inner_html(
    bridge: *mut Bridge,
    handle: u64,
    html: *const c_char,
    html_len: usize,
) -> bool {
    if bridge.is_null() || html.is_null() {
        return false;
    }
    let html = unsafe { std::slice::from_raw_parts(html.cast::<u8>(), html_len) };
    let Ok(html) = std::str::from_utf8(html) else {
        return false;
    };
    unsafe { (*bridge).set_node_inner_html(handle, html) }
}

/// Sets one inline style property on a bridge-created node.
///
/// # Safety
///
/// `bridge` and `handle` must be live. `name` and `value` must reference
/// readable UTF-8 memory for their supplied lengths.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_set_node_style(
    bridge: *mut Bridge,
    handle: u64,
    name: *const c_char,
    name_len: usize,
    value: *const c_char,
    value_len: usize,
) -> bool {
    if bridge.is_null() || name.is_null() || value.is_null() {
        return false;
    }
    let name = unsafe { std::slice::from_raw_parts(name.cast::<u8>(), name_len) };
    let value = unsafe { std::slice::from_raw_parts(value.cast::<u8>(), value_len) };
    let (Ok(name), Ok(value)) = (std::str::from_utf8(name), std::str::from_utf8(value)) else {
        return false;
    };
    unsafe { (*bridge).set_node_style(handle, name, value) }
}

/// Replaces the contents of a bridge-created text node.
///
/// # Safety
///
/// `bridge` and `handle` must be live. `text` must reference readable UTF-8
/// memory for `text_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_set_text_node(
    bridge: *mut Bridge,
    handle: u64,
    text: *const c_char,
    text_len: usize,
) -> bool {
    if bridge.is_null() || text.is_null() {
        return false;
    }
    let text = unsafe { std::slice::from_raw_parts(text.cast::<u8>(), text_len) };
    let Ok(text) = std::str::from_utf8(text) else {
        return false;
    };
    unsafe { (*bridge).set_text_node(handle, text) }
}

/// Replaces the text content of a bridge-created node.
///
/// # Safety
///
/// `bridge` and `handle` must be live. `text` must reference readable UTF-8
/// memory for `text_len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_set_node_text(
    bridge: *mut Bridge,
    handle: u64,
    text: *const c_char,
    text_len: usize,
) -> bool {
    if bridge.is_null() || text.is_null() {
        return false;
    }
    let text = unsafe { std::slice::from_raw_parts(text.cast::<u8>(), text_len) };
    let Ok(text) = std::str::from_utf8(text) else {
        return false;
    };
    unsafe { (*bridge).set_node_text(handle, text) }
}

/// Removes and drops a bridge-created node.
///
/// # Safety
///
/// `bridge` must be live and `handle` must come from this bridge. The caller
/// must not use the handle after a successful call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_remove_node(bridge: *mut Bridge, handle: u64) -> bool {
    if bridge.is_null() {
        return false;
    }
    unsafe { (*bridge).remove_node(handle) }
}

/// Replaces an element's text content by DOM ID and resolves layout.
///
/// # Safety
///
/// `bridge` must be a live pointer returned by `blitz_ui_create`. `id` and
/// `text` must reference readable UTF-8 memory for their supplied lengths. The
/// caller must provide exclusive bridge access for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_set_text_by_id(
    bridge: *mut Bridge,
    id: *const c_char,
    id_len: usize,
    text: *const c_char,
    text_len: usize,
) -> bool {
    if bridge.is_null() || id.is_null() || text.is_null() {
        return false;
    }
    let id = unsafe { std::slice::from_raw_parts(id.cast::<u8>(), id_len) };
    let text = unsafe { std::slice::from_raw_parts(text.cast::<u8>(), text_len) };
    let Ok(id) = std::str::from_utf8(id) else {
        return false;
    };
    let Ok(text) = std::str::from_utf8(text) else {
        return false;
    };
    unsafe { (*bridge).set_text_by_id(id, text) }
}

/// Sets an element attribute by DOM ID and resolves selectors and layout.
///
/// # Safety
///
/// `bridge` must be a live pointer returned by `blitz_ui_create`. `id`, `name`,
/// and `value` must reference readable UTF-8 memory for their supplied lengths.
/// The caller must provide exclusive bridge access for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_set_attribute_by_id(
    bridge: *mut Bridge,
    id: *const c_char,
    id_len: usize,
    name: *const c_char,
    name_len: usize,
    value: *const c_char,
    value_len: usize,
) -> bool {
    if bridge.is_null() || id.is_null() || name.is_null() || value.is_null() {
        return false;
    }
    let id = unsafe { std::slice::from_raw_parts(id.cast::<u8>(), id_len) };
    let name = unsafe { std::slice::from_raw_parts(name.cast::<u8>(), name_len) };
    let value = unsafe { std::slice::from_raw_parts(value.cast::<u8>(), value_len) };
    let (Ok(id), Ok(name), Ok(value)) = (
        std::str::from_utf8(id),
        std::str::from_utf8(name),
        std::str::from_utf8(value),
    ) else {
        return false;
    };
    unsafe { (*bridge).set_attribute_by_id(id, name, value) }
}

/// Replaces an element's parsed HTML fragment by DOM ID and resolves layout.
///
/// # Safety
///
/// `bridge` must be a live pointer returned by `blitz_ui_create`. `id` and
/// `html` must reference readable UTF-8 memory for their supplied lengths. The
/// caller must provide exclusive bridge access for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_set_inner_html_by_id(
    bridge: *mut Bridge,
    id: *const c_char,
    id_len: usize,
    html: *const c_char,
    html_len: usize,
) -> bool {
    if bridge.is_null() || id.is_null() || html.is_null() {
        return false;
    }
    let id = unsafe { std::slice::from_raw_parts(id.cast::<u8>(), id_len) };
    let html = unsafe { std::slice::from_raw_parts(html.cast::<u8>(), html_len) };
    let Ok(id) = std::str::from_utf8(id) else {
        return false;
    };
    let Ok(html) = std::str::from_utf8(html) else {
        return false;
    };
    unsafe { (*bridge).set_inner_html_by_id(id, html) }
}

/// Sets one inline style property by DOM ID and resolves layout.
///
/// # Safety
///
/// `bridge` must be a live pointer returned by `blitz_ui_create`. `id`, `name`,
/// and `value` must reference readable UTF-8 memory for their supplied lengths.
/// The caller must provide exclusive bridge access for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_set_style_by_id(
    bridge: *mut Bridge,
    id: *const c_char,
    id_len: usize,
    name: *const c_char,
    name_len: usize,
    value: *const c_char,
    value_len: usize,
) -> bool {
    if bridge.is_null() || id.is_null() || name.is_null() || value.is_null() {
        return false;
    }
    let id = unsafe { std::slice::from_raw_parts(id.cast::<u8>(), id_len) };
    let name = unsafe { std::slice::from_raw_parts(name.cast::<u8>(), name_len) };
    let value = unsafe { std::slice::from_raw_parts(value.cast::<u8>(), value_len) };
    let (Ok(id), Ok(name), Ok(value)) = (
        std::str::from_utf8(id),
        std::str::from_utf8(name),
        std::str::from_utf8(value),
    ) else {
        return false;
    };
    unsafe { (*bridge).set_style_by_id(id, name, value) }
}

/// Applies completed stylesheet, font, and image loads.
///
/// Returns `true` when the UI must be rendered again.
///
/// # Safety
///
/// `bridge` must be null or a live pointer returned by `blitz_ui_create`, and
/// the caller must provide exclusive access for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_poll_resources(bridge: *mut Bridge) -> bool {
    if bridge.is_null() {
        return false;
    }
    catch_unwind(AssertUnwindSafe(|| unsafe { (*bridge).poll_resources() })).unwrap_or(false)
}

/// Renders one UI frame and returns its GPU submission time in milliseconds.
///
/// # Safety
///
/// `bridge` must be null or a live pointer returned by `blitz_ui_create`, and
/// the caller must provide exclusive access for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_render(bridge: *mut Bridge) -> f64 {
    if bridge.is_null() {
        return -1.0;
    }
    catch_unwind(AssertUnwindSafe(|| unsafe { (*bridge).render() })).unwrap_or(-1.0)
}

/// Closes exported kernel handles and retires the process-owned bridge.
///
/// # Safety
///
/// `bridge` must be null or a pointer returned by `blitz_ui_create` that has
/// not previously been passed to this function. The host must release all
/// D3D11 and EGL views of the shared texture before this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn blitz_ui_destroy(bridge: *mut Bridge) {
    if bridge.is_null() {
        return;
    }
    // The runtime owns one bridge for its process lifetime. WGPU 29 currently
    // faults while dropping a foreign DX12 texture graph, so close the shared
    // kernel handles and retain GPU objects until normal process teardown.
    let mut bridge = unsafe { Box::from_raw(bridge) };
    unsafe {
        let _ = CloseHandle(bridge.shared_handle);
        let _ = CloseHandle(bridge.shared_fence_handle);
    }
    bridge.shared_handle = HANDLE::default();
    bridge.shared_fence_handle = HANDLE::default();
    std::mem::forget(bridge);
}
