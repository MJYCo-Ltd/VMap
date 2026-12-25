#Requires -Version 7.4
# Run after building the selected Release examples. Only the launched processes use the capture layer.
param(
    [ValidateSet('LoadMap', 'LoadQmlMap')]
    [string[]]$Example = @('LoadMap', 'LoadQmlMap'),
    [string]$BuildDir = "$PSScriptRoot\..\build-rel",
    [int]$MaxFirstFrameMs = 15000,
    [ValidateRange(0, 600)][int]$FpsSamples = 0,
    [switch]$RequireHdr,
    [switch]$ValidateVulkan,
    [switch]$CheckLighting,
    [switch]$CheckModels,
    [string]$LayerDir = "$env:VULKAN_SDK\Bin",
    [ValidateRange(4, 8)][int]$CaptureStep = 8,
    [switch]$DenseFps,
    [switch]$OversizeFps,
    [switch]$MeasureGpuMemory,
    [switch]$CheckStorageLimit,
    [ValidateSet(4,6,16)][int]$StorageLimitMiB = 6,
    [switch]$CheckInstancePages
)

$ErrorActionPreference = 'Stop'
$bin = (Resolve-Path -LiteralPath "$PSScriptRoot\..\Bin").Path
$build = (Resolve-Path -LiteralPath $BuildDir).Path
if (!(Test-Path -LiteralPath "$LayerDir\VkLayer_screenshot.json")) {
    throw "VK_LAYER_LUNARG_screenshot unavailable in $LayerDir"
}
if ($ValidateVulkan -and !(Test-Path -LiteralPath "$LayerDir\VkLayer_khronos_validation.json")) {
    throw "VK_LAYER_KHRONOS_validation unavailable in $LayerDir"
}
if ($FpsSamples -and !(Test-Path -LiteralPath "$LayerDir\VkLayer_monitor.json")) {
    throw "VK_LAYER_LUNARG_monitor unavailable in $LayerDir"
}
if (($CheckLighting -or $CheckModels -or $DenseFps -or $OversizeFps -or $CheckInstancePages) -and !(Test-Path -LiteralPath "$bin\VMapEarthLighting.exe")) {
    throw 'Build the Release target VMapEarthLighting before using lighting or reflection checks'
}
if (($DenseFps -or $OversizeFps -or $MeasureGpuMemory) -and !$FpsSamples) { throw 'Benchmarks require a positive -FpsSamples value' }
if ($CheckStorageLimit -and !$CheckModels -and !$OversizeFps) {
    throw '-CheckStorageLimit requires -CheckModels or -OversizeFps'
}
if ($PSBoundParameters.ContainsKey('StorageLimitMiB') -and !$CheckStorageLimit) {
    throw '-StorageLimitMiB requires -CheckStorageLimit'
}
if (($CheckStorageLimit -or $CheckInstancePages) -and !(Test-Path -LiteralPath "$LayerDir\VkLayer_khronos_profiles.json")) {
    throw 'Buffer range simulation requires the Vulkan profiles layer'
}
$layers = if ($ValidateVulkan) { 'VK_LAYER_KHRONOS_validation;VK_LAYER_LUNARG_screenshot' } else { 'VK_LAYER_LUNARG_screenshot' }

function Set-VMapStorageProfile([hashtable]$environment, [string]$dir, [long]$limit) {
    # Scoped to the child process. Both capture and motion use the actual Vulkan device limits path.
    $environment.VK_INSTANCE_LAYERS = 'VK_LAYER_KHRONOS_profiles;' + $environment.VK_INSTANCE_LAYERS
    $environment.VK_KHRONOS_PROFILES_PROFILE_NAME = 'VP_VMAP_storage_limit'
    $environment.VK_KHRONOS_PROFILES_PROFILE_FILE = "$dir\limit.json"
    $environment.VK_KHRONOS_PROFILES_SIMULATE_CAPABILITIES = 'SIMULATE_PROPERTIES_BIT'
    $environment.VK_KHRONOS_PROFILES_EMULATE_PORTABILITY = 'false'
    @{
        '$schema' = 'https://schema.khronos.org/vulkan/profiles-0.8.0-204.json#'
        capabilities = @{ storage = @{ properties = @{ VkPhysicalDeviceProperties = @{ limits = @{
            maxStorageBufferRange = $limit
        } } } } }
        profiles = @{ VP_VMAP_storage_limit = @{
            version = 1; 'api-version' = '1.1.0'; label = "VMap storage range $limit"; capabilities = @('storage')
        } }
    } | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $environment.VK_KHRONOS_PROFILES_PROFILE_FILE
}

function Get-VMapStorageUsage([string[]]$log, [string]$dir, [long]$expectedLimit) {
    $geometry = $instances = 0L
    foreach ($line in ($log -match 'Scene reflection storage:')) {
        if ($line -notmatch 'geometry (\d+) instances (\d+) used (\d+) (\d+) pages (\d+) (\d+) limit (\d+)') {
            throw "Invalid buffer capacity log. See $dir"
        }
        $g, $i, $usedG, $usedI = [long]$Matches[1], [long]$Matches[2], [long]$Matches[3], [long]$Matches[4]
        $gp, $ip, $limit = [int]$Matches[5], [int]$Matches[6], [long]$Matches[7]
        if ($limit -le 0 -or ($expectedLimit -and $limit -ne $expectedLimit) -or
            $gp -ne [math]::Ceiling($usedG / $limit) -or $ip -ne [math]::Ceiling($usedI / $limit) -or
            $g -gt 2 * $limit -or $i -gt 2 * $limit -or $usedG -gt $g -or $usedI -gt $i -or
            $g -lt $geometry -or $i -lt $instances -or ($g -eq $geometry -and $i -eq $instances)) {
            throw "Unexpected page range, incomplete or redundant growth. See $dir"
        }
        $geometry, $instances = $g, $i
        [pscustomobject]@{ Geometry=$g; Instances=$i; UsedGeometry=$usedG; UsedInstances=$usedI; GeometryPages=$gp; InstancePages=$ip }
    }
    if (!$geometry) { throw "Missing reflection buffer evidence. See $dir" }
}

function Test-VMapRenderLog([string]$dir, [bool]$checkHdr) {
    if ($ValidateVulkan -and (Select-String -LiteralPath "$dir\stdout.txt","$dir\stderr.txt" -Quiet -Pattern 'Validation Error|ERROR / SPEC')) {
        throw "Vulkan validation errors. See $dir"
    }
    if ($checkHdr) {
        $messages = Get-Content -LiteralPath "$dir\stderr.txt" -Raw
        if (!$messages -or $messages -notmatch 'HDR scene target: R16G16B16A16_SFLOAT .* D32_SFLOAT' -or
            $messages -match 'using direct rendering|Earth surface cache could not be written|Cesium world failed') {
            throw "Expected HDR and the default tileset. See $dir\stderr.txt"
        }
        if ($messages -notmatch 'Earth lighting textures:.*3600\D+1800.*valid=\s*true.*cloud noise:\s*64\D+64\D+64') {
            throw "Missing embedded night lights or cloud noise. See $dir\stderr.txt"
        }
        $etopo = Get-Item -LiteralPath "$bin\Data\Earth\etopo10_ice_g_i2.bin" -ErrorAction SilentlyContinue
        if ($etopo.Length -ge 2161 * 1081 * 2 -and
            $messages -notmatch 'Earth water mask:.*2160\D+1081.*valid=\s*true') {
            throw "Missing ETOPO water mask. See $dir\stderr.txt"
        }
    }
}

function Test-VMapSatellite([string]$dir, [string[]]$sources) {
    $log = Get-Content -LiteralPath "$dir\stderr.txt","$dir\stdout.txt"
    if ($log -match 'Failed to load texture|SGI texture unsupported or damaged|VMap cannot read model') {
        throw "Model or texture load failure. See $dir"
    }
    if (@($log -match 'Model IBL resource:.*RGBA16F diffuse 32 specular 128 baked levels 8.*RG16F BRDF 128').Count -ne 1 -or
        !($log -match 'Model IBL bound') -or $log -match 'Model IBL (bind )?unavailable') {
        throw "Missing or unbound HDR environment, irradiance, prefiltered reflections or BRDF LUT. See $dir"
    }
    # The two SJ-2 files use the same eight images, with one shared by two materials.
    foreach ($source in $sources) {
        $pattern = 'Model material source:.*' + [regex]::Escape($source) + '.*unique images=\s*8\b'
        if (!($log -match $pattern)) { throw "Incomplete textures for $source. See $dir" }
    }
}

# A hidden Qt window has no Process.MainWindowHandle. Close just the example we started.
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class VMapTestWindow {
    delegate bool Callback(IntPtr handle, IntPtr data);
    [DllImport("user32.dll")] static extern bool EnumWindows(Callback callback, IntPtr data);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent, Callback callback, IntPtr data);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out int id);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder title, int size);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
    // The SDK monitor updates the embedded Vulkan window, not the outer Qt title.
    public static string MonitorTitle(int processId) {
        string result = null;
        EnumWindows((h, data) => {
            GetWindowThreadProcessId(h, out int id);
            if (id != processId) return true;
            EnumChildWindows(h, (child, unused) => {
                var text = new StringBuilder(128);
                GetWindowText(child, text, text.Capacity);
                if (!text.ToString().Contains("FPS =")) return true;
                result = text.ToString();
                return false;
            }, IntPtr.Zero);
            return result == null;
        }, IntPtr.Zero);
        return result;
    }
    public static void Close(int processId, string title) {
        EnumWindows((h, data) => {
            GetWindowThreadProcessId(h, out int id);
            if (id != processId) return true;
            var text = new StringBuilder(128);
            GetWindowText(h, text, text.Capacity);
            if (text.ToString() != title) return true;
            PostMessage(h, 0x10, IntPtr.Zero, IntPtr.Zero);
            return false;
        }, IntPtr.Zero);
    }
}
'@

foreach ($name in $Example) {
    $dir = (New-Item -ItemType Directory -Force -Path "$build\startup-$name").FullName
    $environment = @{
        VK_LAYER_PATH = $LayerDir
        VK_INSTANCE_LAYERS = $layers
        VK_SCREENSHOT_FRAMES = '0,5,30'
        VK_SCREENSHOT_DIR = $dir
    }
    $start = [DateTime]::UtcNow
    $process = Start-Process -FilePath "$bin\$name.exe" -WorkingDirectory $bin -WindowStyle Hidden -PassThru `
        -Environment $environment -RedirectStandardError "$dir\stderr.txt" -RedirectStandardOutput "$dir\stdout.txt"
    try {
        foreach ($frame in 0,5,30) {
            $path = "$dir\$frame.ppm"
            $deadline = $frame -eq 0 ? $start.AddMilliseconds($MaxFirstFrameMs) : [DateTime]::UtcNow.AddSeconds(15)
            do {
                if ($process.HasExited) { throw "$name exited with $($process.ExitCode) before frame $frame" }
                if ([DateTime]::UtcNow -gt $deadline) { throw "$name timed out waiting for frame $frame. See $dir" }
                Start-Sleep -Milliseconds 80
                $file = Get-Item -LiteralPath $path -ErrorAction SilentlyContinue
                if (!$file -or $file.LastWriteTimeUtc -lt $start) { continue }
                # The layer creates the PPM before writing its pixels. Wait for the full RGB payload.
                if ($file.Length -lt 32) { continue }
                try {
                    $pixels = [IO.File]::ReadAllBytes($path)
                } catch [IO.IOException] {
                    # The SDK locks each PPM until the last row has been written.
                    if (($_.Exception.HResult -band 0xffff) -ne 32) { throw }
                    continue
                }
                $ppm = [Text.Encoding]::ASCII.GetString($pixels, 0, 32)
                if ($ppm -notmatch '^P6\s+(\d+)\s+(\d+)\s+255\s') { throw "Invalid capture $path" }
                $offset = $Matches[0].Length
                if ($pixels.Length -eq $offset + 3 * [int]$Matches[1] * [int]$Matches[2]) { break }
            } while ($true)
            $elapsed = [int]([IO.File]::GetLastWriteTimeUtc($path) - $start).TotalMilliseconds
            Write-Output "$name frame $frame at $elapsed ms ($path)"
            if ($frame -eq 0 -and $elapsed -gt $MaxFirstFrameMs) { throw "$name missed first frame budget" }
            # A cleared swapchain alone does not constitute a rendered scene.
            $colors = [Collections.Generic.HashSet[int]]::new()
            for ($i = $offset; $i -lt $pixels.Length - 3 -and $colors.Count -lt 16; $i += 3 * 379) {
                [void]$colors.Add([BitConverter]::ToInt32($pixels, $i) -band 0xffffff)
            }
            if ($colors.Count -lt 16) { throw "Blank or nearly uniform frame $path" }
        }
    } finally {
        if (!$process.HasExited) {
            [VMapTestWindow]::Close($process.Id, "VMap $name")
            if (!$process.WaitForExit(10000)) { throw "$name did not close (PID $($process.Id))" }
        }
    }
    if ($process.ExitCode -ne 0) { throw "$name exited with $($process.ExitCode)" }
    Test-VMapRenderLog $dir $RequireHdr.IsPresent
    if ($CheckModels -and $name -eq 'LoadMap') {
        Test-VMapSatellite $dir @('out.osgt','shixian-2.flt')
    }
    Write-Output "$name exit 0"
}

if ($RequireHdr) {
    # Inspect the mesh actually referenced by the examples, including on cache hits.
    $earth = "$bin\Data\Earth"
    $tileset = Get-Content -LiteralPath "$earth\ellipsoid\tileset.json" -Raw | ConvertFrom-Json
    $glb = [IO.File]::ReadAllBytes("$earth\ellipsoid\$($tileset.root.content.uri)")
    $jsonSize = [BitConverter]::ToUInt32($glb, 12)
    $mesh = [Text.Encoding]::UTF8.GetString($glb, 20, $jsonSize) | ConvertFrom-Json
    $data = 28 + $jsonSize
    $primitive = $mesh.meshes[0].primitives[0]
    $positions = $mesh.accessors[$primitive.attributes.POSITION]
    $indices = $mesh.accessors[$primitive.indices]
    # vsgCs expands the entire index stream if a normal map lacks a tangent basis.
    if ($null -eq $primitive.attributes.TANGENT) { throw 'Missing Earth tangents' }
    $tangent = $mesh.accessors[$primitive.attributes.TANGENT]
    if ($tangent.type -ne 'VEC4' -or
        $tangent.count -ne $positions.count -or $tangent.componentType -ne 5126) {
        throw 'Earth tangents are missing or malformed'
    }
    $xyz = $data + $mesh.bufferViews[$positions.bufferView].byteOffset
    $triangles = $data + $mesh.bufferViews[$indices.bufferView].byteOffset
    # The equatorial face must point outwards, otherwise two-sided shading reverses day and night.
    $middle = 3 * [Math]::Floor($indices.count / 6)
    $vertices = foreach ($i in 0..2) {
        $offset = $xyz + 12 * [BitConverter]::ToUInt32($glb, $triangles + 4 * ($middle + $i))
        [Numerics.Vector3]::new([BitConverter]::ToSingle($glb, $offset),
            [BitConverter]::ToSingle($glb, $offset + 4), [BitConverter]::ToSingle($glb, $offset + 8))
    }
    $face = [Numerics.Vector3]::Cross(($vertices[1] - $vertices[0]), ($vertices[2] - $vertices[0]))
    if ([Numerics.Vector3]::Dot($face, $vertices[0]) -le 0) { throw 'Inverted Earth triangle' }

    $material = $mesh.materials[$primitive.material]
    $mr = $material.pbrMetallicRoughness.metallicRoughnessTexture
    if (!$mr -or !$material.normalTexture) { throw 'Missing Earth material textures' }
    if ((Get-Item -LiteralPath "$earth\etopo10_ice_g_i2.bin" -ErrorAction SilentlyContinue).Length -ge 2161 * 1081 * 2) {
        # Compare real mesh positions at the same latitude. Ellipsoid curvature cancels
        # and the expected elevation comes directly from the source ETOPO sample.
        $rows = [int][Math]::Sqrt($indices.count / 12)
        $cols = 2 * $rows
        if ($positions.count -ne ($rows + 1) * ($cols + 1)) { throw 'Unexpected Earth grid layout' }
        $heights = [IO.File]::ReadAllBytes("$earth\etopo10_ice_g_i2.bin")
        $latitude = 28
        $row = [int][Math]::Round((90 - $latitude) * $rows / 180)
        $points = foreach ($longitude in 87,-150,-160,-180,180) {
            $column = [int][Math]::Round((180 + $longitude) * $cols / 360)
            $offset = $xyz + 12 * ($row * ($cols + 1) + $column)
            [Numerics.Vector3]::new([BitConverter]::ToSingle($glb, $offset),
                [BitConverter]::ToSingle($glb, $offset + 4), [BitConverter]::ToSingle($glb, $offset + 8))
        }
        $expected = [BitConverter]::ToInt16($heights, 2 * ((90 - $latitude) * 6 * 2161 + (180 + 87) * 6))
        $relief = $points[0].Length() - $points[1].Length()
        if ($expected -le 0 -or [Math]::Abs($relief - $expected) -gt 2) {
            throw "Terrain height mismatch near 87E 28N. ETOPO $expected m, mesh $relief m"
        }
        if ([Math]::Abs($points[1].Length() - $points[2].Length()) -gt 1 -or
            [Numerics.Vector3]::Distance($points[3], $points[4]) -gt 1) {
            throw 'Ocean height or antimeridian seam mismatch'
        }
        Write-Output "Earth relief at 87E 28N: $relief m, ETOPO $expected m"

        $image = $mesh.images[$mesh.textures[$mr.index].source]
        $view = $mesh.bufferViews[$image.bufferView]
        $stream = [IO.MemoryStream]::new($glb, ($data + $view.byteOffset), $view.byteLength, $false)
        $texture = [Drawing.Bitmap]::new($stream)
        try {
            # Pacific (150 W, 0 N) and Sahara (15 E, 23 N). glTF stores roughness in green.
            $sea = $texture.GetPixel([int]($texture.Width / 12), [int]($texture.Height / 2))
            $land = $texture.GetPixel([int]($texture.Width * 195/360), [int]($texture.Height * 67/180))
            if ($land.G -le $sea.G -or $sea.B -ne 0 -or $land.B -ne 0) { throw 'Unexpected land/ocean material' }
            Write-Output "Earth roughness (8-bit): ocean $($sea.G), land $($land.G)"
        } finally {
            $texture.Dispose()
            $stream.Dispose()
        }
    }
}

if ($FpsSamples) {
    # Use a fresh process without the screenshot and validation layers. The monitor
    # counts Vulkan presentations, independently of the requested render-loop rate.
    $benchmarks = @($Example)
    if ($CheckModels) { $benchmarks += 'VMapEarthLighting', 'VMapReflections', 'VMapProbeMotion' }
    if ($DenseFps) { $benchmarks += 'VMapProbeDense' }
    if ($OversizeFps) { $benchmarks += 'VMapProbeOversize' }
    foreach ($name in $benchmarks) {
        $sphere = $name -in 'VMapProbeDense','VMapProbeOversize'
        $appName = $sphere -or $name -in 'VMapReflections','VMapProbeMotion' ? 'VMapEarthLighting' : $name
        $dir = (New-Item -ItemType Directory -Force -Path "$build\fps-$name").FullName
        $environment = @{ VK_LAYER_PATH = $LayerDir; VK_INSTANCE_LAYERS = 'VK_LAYER_LUNARG_monitor' }
        if ($appName -eq 'VMapEarthLighting') {
            $environment.VMAP_TEST_MODEL = (Resolve-Path -LiteralPath "$PSScriptRoot\LightingFixture.gltf").Path
            $environment.VMAP_TEST_MODEL_FPS = switch ($name) {
                VMapReflections { 'reflections' }
                VMapProbeMotion { 'moving' }
                VMapProbeDense { 'dense' }
                VMapProbeOversize { 'oversize' }
                default { 'satellite' }
            }
            $environment.VK_SCREENSHOT_DIR = $dir
            $environment.VMAP_TEST_INSTANCE_PAGES = $null
            if ($CheckStorageLimit -and $name -eq 'VMapProbeOversize') {
                Set-VMapStorageProfile $environment $dir ($StorageLimitMiB * 1MB)
            }
        }
        $process = Start-Process -FilePath "$bin\$appName.exe" -WorkingDirectory $bin -WindowStyle Hidden -PassThru `
            -Environment $environment -RedirectStandardError "$dir\stderr.txt" -RedirectStandardOutput "$dir\stdout.txt"
        try {
            Start-Sleep -Seconds 4
            $samples = foreach ($i in 1..$FpsSamples) {
                Start-Sleep -Seconds 1
                $process.Refresh()
                if ($process.HasExited -or !$process.Responding) { throw "$name unavailable at FPS sample $i" }
                $title = [VMapTestWindow]::MonitorTitle($process.Id)
                if ($title -notmatch 'FPS\s*=\s*([0-9]+(?:\.[0-9]+)?)') {
                    throw "$name missing Vulkan monitor sample $i. See $dir"
                }
                [pscustomobject]@{ Utc = [datetime]::UtcNow.ToString('o'); FPS = [double]$Matches[1] }
            }
            if ($MeasureGpuMemory) {
                # Sample after timing so querying the Windows counters cannot change the FPS sampling cadence.
                $prefix = "\GPU Process Memory(pid_$($process.Id)_*)"
                $memory = Get-Counter -Counter "$prefix\Dedicated Usage","$prefix\Shared Usage" -MaxSamples 3 |
                    ForEach-Object {
                        $counters = $_.CounterSamples
                        $row = [ordered]@{ Utc = $_.Timestamp.ToUniversalTime().ToString('o') }
                        foreach ($kind in 'Dedicated','Shared') {
                            $values = @($counters | Where-Object { $_.Path.EndsWith("\$kind Usage",[StringComparison]::OrdinalIgnoreCase) })
                            if (!$values.Count -or ($values | Where-Object { $_.Status -gt 1 })) { throw "Invalid $kind GPU counter for $name" }
                            $row[$kind] = [long]($values | Measure-Object CookedValue -Sum).Sum
                        }
                        [pscustomobject]$row
                    }
                $memory | Export-Csv -NoTypeInformation -LiteralPath "$dir\gpu-memory.csv"
            }
        } finally {
            if (!$process.HasExited) {
                [VMapTestWindow]::Close($process.Id, "VMap $appName")
                if (!$process.WaitForExit(10000)) { throw "$name did not close (PID $($process.Id))" }
            }
        }
        if ($process.ExitCode -ne 0) { throw "$name FPS run exited with $($process.ExitCode)" }
        Test-VMapRenderLog $dir $RequireHdr.IsPresent
        if ($appName -eq 'VMapEarthLighting') {
            if ($name -eq 'VMapEarthLighting') { Test-VMapSatellite $dir @('shixian-2.flt') }
            $log = Get-Content -LiteralPath "$dir\stderr.txt"
            $sourcePattern = $sphere ? "$($environment.VMAP_TEST_MODEL_FPS)\.gltf" : 'marker\.gltf'
            if (!($log -match 'Scene reflections: active') -or
                (!$sphere -and !($log -match 'Scene reflection probe:')) -or
                ($name -ne 'VMapEarthLighting' -and (!($log -match 'mirror\.gltf') -or !($log -match $sourcePattern) -or
                    @($log -match 'Model IBL bound:').Count -lt 2))) {
                throw "Near benchmark missing active reflections or fixture materials. See $dir"
            }
            if (($sphere -or $name -eq 'VMapProbeMotion') -and
                ((Get-Content -Raw -LiteralPath "$dir\stdout.txt") -notmatch 'Offscreen beacon updates: (\d+)' -or
                 [int]$Matches[1] -lt $FpsSamples * 10)) {
                throw "Missing sustained offscreen movement. See $dir"
            }
            if ($sphere) {
                if ($log -match 'Scene reflection atlas:') { throw "Exact-only scene allocated a full probe atlas. See $dir" }
                $trace = ($log -match 'Scene reflection geometry:') -join ' '
                $transfers = ($log -match 'Scene reflection geometry uploads:') -join ' '
                $slices = $name -eq 'VMapProbeOversize' ? 352 : 256
                # At most one degenerate triangle per longitude at each pole.
                if ($trace -notmatch 'triangles\s+(\d+) instances \d+ mode exact' -or
                    [int]$Matches[1] -lt $slices * ($slices - 2) + 2) {
                    throw "Dense benchmark must trace the full sphere and mirror. See $dir"
                }
                if ($name -eq 'VMapProbeOversize') {
                    $limit = $CheckStorageLimit ? $StorageLimitMiB * 1MB : 0
                    $storage = @(Get-VMapStorageUsage $log $dir $limit)
                    # Same full sphere that used 12,909,760 bytes before material sharing.
                    if ($storage.Count -ne 1 -or $storage[0].Geometry -gt 8MB -or
                        ($limit -and $limit -le 6MB -and $storage[0].GeometryPages -ne 2)) {
                        throw "Expected compact storage and the requested page span for the moving sphere. See $dir"
                    }
                }
                # The UI produces 16 ms motion ticks even when presentation is throttled.
                # Count transform refreshes against presented frames, independently of UI ticks.
                $presented = ($samples | Measure-Object -Property FPS -Sum).Sum
                if ($transfers -notmatch 'geometry (\d+) instances (\d+)' -or [int]$Matches[1] -ne 1 -or
                    [int]$Matches[2] -lt [math]::Ceiling(0.9 * $presented)) {
                    throw "Expected one geometry upload and ongoing transform updates. See $dir"
                }
            }
            if (!(Select-String -LiteralPath "$dir\stderr.txt" -SimpleMatch 'Scene sun shadows: active' -Quiet)) {
                throw "Near model FPS run did not enable the shadow map. See $dir"
            }
        }
        $samples | Export-Csv -NoTypeInformation -LiteralPath "$dir\samples.csv"
        $stats = $samples | Measure-Object -Property FPS -Average -Minimum -Maximum
        if ($stats.Count -ne $FpsSamples -or $stats.Minimum -le 0) { throw "$name invalid FPS samples" }
        Write-Output ("{0} FPS ({1} samples): mean {2:F2} min {3:F2} max {4:F2} exit 0" -f `
            $name, $stats.Count, $stats.Average, $stats.Minimum, $stats.Maximum)
    }
}

foreach ($scene in 'earth','model','instances') {
    $instancePages = $scene -eq 'instances'
    $models = $scene -ne 'earth'
    if ($instancePages ? !$CheckInstancePages : ($models ? !$CheckModels : !$CheckLighting)) { continue }
    $lastCapture = $instancePages ? 6 : ($models ? 59 : 24)
    # Each capture advances the test's simulation clock. Never reuse a previous run's frames.
    $dir = (New-Item -ItemType Directory -Path "$build\$scene-lighting-$(Get-Date -Format yyyyMMdd-HHmmssfff)").FullName
    $environment = @{
        VK_LAYER_PATH = $LayerDir
        VK_INSTANCE_LAYERS = $layers
        # Let the initial TMS imagery arrive before choosing a daylight reference.
        # Subsequent captures change the viewpoint/date in the same running scene.
        VK_SCREENSHOT_FRAMES = (0..$lastCapture | ForEach-Object { 24 + $CaptureStep * $_ }) -join ','
        VK_SCREENSHOT_DIR = $dir
        VMAP_TEST_MODEL = $models ? (Resolve-Path -LiteralPath "$PSScriptRoot\LightingFixture.gltf").Path : $null
        VMAP_TEST_MODEL_FPS = $null
        VMAP_TEST_STORAGE_LIMIT = $null
        VMAP_TEST_INSTANCE_PAGES = $instancePages ? '1' : $null
    }
    $limit = 0
    if ($instancePages) {
        $limit = 64KB
    } elseif ($models -and $CheckStorageLimit) {
        $limit = $StorageLimitMiB * 1MB
        $environment.VMAP_TEST_STORAGE_LIMIT = "$StorageLimitMiB"
    }
    if ($limit) { Set-VMapStorageProfile $environment $dir $limit }
    $process = Start-Process -FilePath "$bin\VMapEarthLighting.exe" -WorkingDirectory $bin -WindowStyle Hidden -PassThru `
        -Environment $environment -RedirectStandardError "$dir\stderr.txt" -RedirectStandardOutput "$dir\stdout.txt"
    # The app times out on stalled progress. Bound the whole run as well,
    # allowing the long sequence to finish on a throttled desktop.
    $limitMs = 70000 + [int]($environment.VK_SCREENSHOT_FRAMES.Split(',')[-1]) * 300
    if (!$process.WaitForExit($limitMs)) { throw "Lighting test timed out (PID $($process.Id)). See $dir" }
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) { throw "Lighting test exited with $($process.ExitCode). See $dir" }
    Test-VMapRenderLog $dir $true
    if ($models) {
        $log = Get-Content -LiteralPath "$dir\stderr.txt"
        $storage = @(Get-VMapStorageUsage $log $dir $limit)
        $peak = $storage[-1]
        Write-Output "Peak reflection storage (bytes): geometry $($peak.Geometry) instances $($peak.Instances)"
        if (@($log -match 'Scene reflection atlas:').Count -ne 1) {
            throw "Expected one shared depth probe atlas for the full run. See $dir"
        }
        if ($instancePages) {
            $order = ($log -match 'Scene reflections: |Scene reflection atlas:') -join ' '
            if ($order -notmatch 'Scene reflections: inactive.*Scene reflections: active.*Scene reflection atlas:') {
                throw "Expected deferred probe atlas allocation on entering the near view. See $dir"
            }
            if (!($storage | Where-Object InstancePages -eq 2) -or ($log -match 'GPU capacity exceeded') -or
                !($log -match 'Scene reflection geometry: .* mode hybrid')) { throw "Missing instance paging. See $dir" }
            Write-Output "VMapEarthLighting instance paging exit 0 ($dir)"
            continue
        }
        Test-VMapSatellite $dir @('shixian-2.flt','out.obj')
        if (!($log -match 'Scene reflection probes:\s+[23]\b') -or ($log -match 'complete-scene budget exceeded')) {
            throw "Multi-point reflection capture unavailable or exceeded the old scene limit. See $dir"
        }
        if (!($log -match 'Scene reflection geometry: .* mode hybrid') -or
            !($log -match 'Scene reflection geometry: .* mode exact')) {
            throw "Both geometry-assisted probes and direct dense geometry are required. See $dir"
        }
        $transitions = ($log -match 'Scene reflection geometry: .* mode exact|Scene ray geometry: GPU capacity exceeded') -join ' '
        if ($limit -and $limit -le 6MB -and !($storage | Where-Object GeometryPages -eq 2)) {
            throw "The simulated device never used both geometry pages. See $dir"
        }
        if ($limit -eq 4MB) {
            if ($transitions -notmatch 'mode exact.*GPU capacity exceeded.*mode exact.*GPU capacity exceeded') {
                throw "Expected complete fallback, recovery and repeat fallback beyond two pages. See $dir"
            }
        } elseif (!($storage | Where-Object UsedGeometry -gt 8MB) -or !($storage | Where-Object UsedInstances -gt 64KB) -or
            $peak.Geometry -gt 12MB -or $transitions -match 'GPU capacity exceeded') {
            throw "Expected compact geometry, full instance growth and uninterrupted exact tracing. See $dir"
        }
        $sequence = ($log -match 'Scene reflections: ' | ForEach-Object { ($_ -split 'Scene reflections: ')[1].Split(' ')[0] }) -join ','
        if ($sequence -notmatch '\bactive,inactive,active,inactive,active\b' -or !($log -match 'Earth surface shadows: receiver-plane PCF')) {
            throw "Missing terrain shadow filtering or reflection transitions through 2D, removal and user map. See $dir"
        }
    }
    if (!$models -and (Test-Path -LiteralPath "$bin\Data\Earth\dem.tif") -and
        !(Select-String -LiteralPath "$dir\stderr.txt" -SimpleMatch 'Local terrain patch:' -Quiet)) {
        throw "Near terrain did not load. See $dir\stderr.txt"
    }
    Write-Output "VMapEarthLighting exit 0 ($dir)"
}
