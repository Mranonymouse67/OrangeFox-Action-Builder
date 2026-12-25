# Prebuilt GPU worker

Empty by default. The "Build GPU worker" step in Build.yml checks for
`ofox-gpu-worker` in this folder first:

- Present  -> it's copied straight into the build (no Docker/QEMU/Mesa
  compile, step finishes in seconds instead of up to 180 minutes).
- Missing  -> the workflow falls back to building Mesa/Turnip from
  source as before, and uploads the result as a workflow artifact
  named "ofox-gpu-prebuilt".

## One-time setup
1. Run the Build workflow once with `gpu_renderer: true` and nothing
   committed here yet (first run will build from source).
2. Download the "ofox-gpu-prebuilt" artifact from that run's summary page.
3. Unzip it and commit its contents here, so this folder contains:
   - prebuilt/ofox-gpu-worker
   - prebuilt/lib/libvulkan_freedreno.so
   - prebuilt/lib/ld-musl-aarch64.so.1
   - prebuilt/lib/<any other .so files ldd pulled in>
4. Every later run with `gpu_renderer: true` now uses this committed
   copy and skips the slow build.

Re-do steps 1-3 any time worker.cpp, quad.vert/frag, or the pinned
Mesa version in worker/build.sh changes - the committed binary does
not rebuild itself.
