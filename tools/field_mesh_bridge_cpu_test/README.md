# Field mesh bridge – CPU-only regression
From the repository root:

```sh
c++ -std=c++17 -O2 -Wall -Wextra -Werror -Itools/field_mesh_bridge_cpu_test/stubs tools/field_mesh_bridge_cpu_test/test.cpp -o /tmp/field_mesh_bridge_cpu_test
/tmp/field_mesh_bridge_cpu_test
```

Runs the real preset sampler, extractor and triangle-list conversion for each preset at all editor resolutions (16 through 48). Checks the bridge's new-entity precondition, finite values, normals, UVs, draw budget, float collapse and propagation of upload failure. Only the final device upload and ECS lookup are test doubles. This does **not** measure GPU time or validate DirectX rendering, meshlets, ray tracing, shadows, save/load, or undo. Do not add the stubs to engine include paths.
