# AfterLive GLX sun shadows

## Reproduction

On Arabian Nights (molten), stand in the upper doorway near camera position
(942, 1112, 130), looking down about 16 degrees. Turn from yaw -152 to -150.
In the earlier renderer a strip of floor changed from sunlit to dark. This
also occurred with the BSP cache and GPU caster program disabled.

The camera list was missing off-screen occluders. Frustum fitting, visible
far distance and view-space split selection could also change the shadow
projection or select a different cascade during a turn.

## Implementation

* Draw eligible static faces, grids and triangle surfaces from BSP model zero.
  Cull against the light volume. Cache depth only, independently per cascade.
  Restore that depth before drawing moving brush entities, animated models and
  deforming surfaces. Map loads and atlas recreation invalidate the saved tiles.
* Use radial splits, a fixed light-space depth range covering the world, and
  an integer-texel grid around the camera. Blend over the last tenth of each
  split with complementary exponents because receiver passes multiply.
* Use a depth-only ARB vertex program for caster bias when supported. Keep the
  CPU fallback and conservatively skip out-of-range IQM receivers. Point lights,
  Vulkan and RTX are outside the scope of this patch.

## Controls and checks

Enable r_csmShadows 1 before loading the renderer. Use r_speeds 4 for
cascade bounds, BSP hits, misses and submitted surfaces. r_csmWorldCache 0
redraws static depth. r_csmFastPath 0 disables GPU caster bias and receiver
culling. For unattended measurements only, use com_headless 2 with
r_headlessBenchmark 1 to keep the back end running between captures.

The integrated AfterLive Windows x64 client was tested at 960 x 720 with
two 512-pixel cascades and a 1280-unit radius. In two eight-angle sweeps on
each of Arabian Nights and Blood Covenant, both grids stayed fixed while
turning. Walking across cell boundaries refreshed the affected tiles.
The floor can now remain darker where a previously unseen roof blocks the sun.
The tests cover selected locations, not all maps or GPUs.

Run tests/csm_plan_source_tests.py, tests/csm_shadow_cache_source_tests.py
and tests/dlight_shadow_bias_tests.py for the source checks. Keep this work on
the owner's fork branches while additional visual checks are pending.
