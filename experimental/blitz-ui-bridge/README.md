# Blitz UI Bridge

Experimental Windows bridge for rendering Blitz HTML/CSS into a shared D3D12 texture.

The bridge combines Stylo, Taffy, and Vello Hybrid. A native host can open the exported NT handle on a D3D11 device, wait on the exported shared fence, and sample the texture without CPU readback.

## Build

```powershell
$env:WGPU_BACKEND = "dx12"
cargo build --release
```

The output library is `target/release/blitz_ui_bridge.dll`.

## Frame protocol

1. Create one `BlitzUiBridge` for the process.
2. Open `blitz_ui_shared_handle()` on the consumer D3D11 device.
3. Open `blitz_ui_fence_handle()` as a D3D11 fence.
4. Mirror text, attributes, parsed `innerHTML`, and style updates with the `blitz_ui_set_*_by_id()` functions. Runtime-created nodes use the `create`, `append`, `set_node_*`, and `remove_node` handle APIs.
5. Call `blitz_ui_render()` when the UI is dirty.
6. Wait for `blitz_ui_fence_value()` before sampling the texture.
7. Query visible root bounds with `blitz_ui_get_bounds_by_id()`.
8. Composite only those premultiplied-alpha texture rectangles before presentation.

The renderer transitions the shared texture from D3D12 render-target state to common state before signaling the fence. It restores render-target state on the next UI frame.

## Lifecycle limitation

WGPU 29 faults when explicitly dropping this imported foreign-texture graph. `blitz_ui_destroy()` closes both shared kernel handles and retains the GPU graph until normal process teardown. The intended runtime ownership is one bridge per process. Explicit hot-reload destruction remains unfinished.
