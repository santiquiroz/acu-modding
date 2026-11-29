Headers from the AMD FidelityFX SDK v2.3.0 (MIT, see LICENSE.txt).
Runtime DLLs (amd_fidelityfx_loader_dx12.dll, amd_fidelityfx_upscaler_dx12.dll) are not in the repo: tools/build-upscale.ps1 -Deploy copies them from a local SDK build into ACUFixes\plugins\ACUUpscale-fidelityfx (not plugins\ itself: the ACUFixes loader would list them as plugins).
