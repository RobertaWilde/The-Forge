# Post-processing chain resize verification

`postprocess_resize_test.cpp` is a standalone, GPU-free model of the
Visibility Buffer 2 post-processing chain in
`Examples_3/Visibility_Buffer2/src/Visibility_Buffer.cpp`.

It mirrors the render target ownership, barrier state machine and
present-source selection and runs 1000 consecutive window resizes across
different aspect ratios to verify the three resize requirements:

- every size-dependent render target is recreated at the new dimensions, so
  viewport/scissor math and the window aspect ratio stay correct (no stretch,
  no black borders);
- the frame-scoped screen target always resolves to a live target, including
  the regression case where the curve conversion pass used to permanently
  repoint a global screen target pointer;
- recreation stays well below the 100 ms budget and no render target leaks
  across resize cycles.

It also checks the platform `requestReload` bit-flag merge semantics so that
reload requests issued in the same frame (for example resize plus a render
target quality change) accumulate instead of overwriting each other.

Run with:

```
make -C artifacts test
```
