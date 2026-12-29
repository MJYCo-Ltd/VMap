#Requires -Version 7.4
# Run after building the selected Release examples. Only the launched processes use the capture layer.
param(
    [ValidateSet('LoadMap', 'LoadQmlMap')]
    [string[]]$Example = @('LoadMap', 'LoadQmlMap'),
    [string]$BuildDir = "$PSScriptRoot\..\build-rel",
    [int]$MaxFirstFrameMs = 15000,
    [ValidateRange(0, 600)][int]$FpsSamples = 0,
    [switch]$MeasureFrameTimes,
    [switch]$ColdTileCache,
    [switch]$RequireHdr,
    [switch]$ValidateVulkan,
    [switch]$CheckMultiScene,
    [switch]$CheckLighting,
    [switch]$CheckModels,
    [string]$LayerDir = "$env:VULKAN_SDK\Bin",
    [ValidateRange(4, 8)][int]$CaptureStep = 8,
    [ValidateRange(0, 240)][int]$OceanSettleFrames = 48,
    [switch]$DenseFps,
    [switch]$OversizeFps,
    [switch]$MeasureGpuMemory,
    [switch]$MeasureGpuTimes,
    [switch]$CheckStorageLimit,
    [ValidateSet(4,6,16)][int]$StorageLimitMiB = 6,
    [switch]$CheckInstancePages,
    [switch]$CheckCamera,
    [switch]$CheckTianditu,
    [switch]$CheckTerrainLod,
    [switch]$CheckTerrainView,
    [switch]$CheckSky,
    [switch]$SkyFps,
    [switch]$CheckWeather,
    [switch]$WeatherFps,
    [switch]$CheckWeatherFallback,
    [switch]$CheckGfs,
    [switch]$CheckGfsProfile,
    [double]$ProfileLongitude = -150.0,
    [double]$ProfileLatitude = -25.0,
    [switch]$CheckLiveOrbit,
    [ValidateRange(0,36000)][int]$WeatherFrame = 0,
    [switch]$CheckProductImports,
    [string]$ProductBin = "$PSScriptRoot\..\Bin",
    [string]$Dumpbin = 'dumpbin.exe'
)

function Get-Rec709([double]$Red, [double]$Green, [double]$Blue) {
    return 0.2126 * $Red + 0.7152 * $Green + 0.0722 * $Blue
}

function Assert-VMapVulkanLog([string[]]$paths) {
    if (Select-String -LiteralPath $paths -Quiet -Pattern 'Validation Error|ERROR /') {
        throw "Vulkan validation errors. See $($paths -join ', ')"
    }
}

$ErrorActionPreference = 'Stop'
if ($CheckProductImports -or $PSBoundParameters.ContainsKey('ProductBin') -or $PSBoundParameters.ContainsKey('Dumpbin')) {
    if (!$CheckProductImports) { throw '-ProductBin and -Dumpbin require -CheckProductImports' }
    if (!$IsWindows) { throw '-CheckProductImports requires Windows' }
    $otherParameters = @($PSBoundParameters.Keys | Where-Object { $_ -notin 'CheckProductImports', 'ProductBin', 'Dumpbin' })
    if ($otherParameters.Count -or $args.Count) {
        throw "-CheckProductImports cannot be combined with other arguments: $($otherParameters -join ', ') $($args -join ' ')"
    }
    if ([string]::IsNullOrWhiteSpace($Dumpbin) -or [IO.Path]::GetFileName($Dumpbin) -ine 'dumpbin.exe' -or $Dumpbin.Contains('*') -or $Dumpbin.Contains('?')) {
        throw '-Dumpbin must identify dumpbin.exe'
    }
    if ($PSBoundParameters.ContainsKey('Dumpbin')) {
        $Dumpbin = (Resolve-Path -LiteralPath $Dumpbin -ErrorAction Stop).Path
        if (!(Test-Path -LiteralPath $Dumpbin -PathType Leaf)) { throw "dumpbin.exe not found: $Dumpbin" }
    }
    $dumpbinCommand = Get-Command -CommandType Application -Name $Dumpbin -ErrorAction Stop | Select-Object -First 1
    if (!$dumpbinCommand) { throw "dumpbin.exe not found: $Dumpbin" }
    $productBinPath = (Resolve-Path -LiteralPath $ProductBin -ErrorAction Stop).Path
    $productFiles = 'SceneCore.dll', 'ExternShape.dll', 'LoadMap.exe', 'LoadQmlMap.exe'
    $comModulePattern = '^(?:ole32|oleaut32|combase|oleacc|api-ms-win-core-com-[a-z0-9-]+|api-ms-win-downlevel-ole32-[a-z0-9-]+|api-ms-win-core-winrt-l[0-9]+-[0-9]+-[0-9]+)\.dll$'
    $comFunctionPattern = '^(?:CoInitialize|CoInitializeEx|CoUninitialize|CoGetApartmentType|CoCreateInstance|CoCreateInstanceEx|CoTaskMemAlloc|CoTaskMemFree|OleInitialize|OleUninitialize|RegisterDragDrop|RevokeDragDrop|DoDragDrop|RoInitialize|RoUninitialize)$'
    $dllPattern = '^\s+([A-Za-z0-9][A-Za-z0-9._-]*\.dll)\s*$'
    $symbolPattern = '^\s+(?:[0-9a-f]{8,16}\s+)?[0-9a-f]+\s+([A-Za-z_]\w*)\s*$'
    foreach ($fileName in $productFiles) {
        $filePath = Join-Path $productBinPath $fileName
        if (!(Test-Path -LiteralPath $filePath -PathType Leaf)) { throw "ProductBin is missing $fileName" }
        $output = & $dumpbinCommand.Source /nologo /imports $filePath 2>&1
        if ($LASTEXITCODE -ne 0) { throw "dumpbin failed for ${fileName} (exit $LASTEXITCODE)" }
        $matchesFound = @()
        $dllCount = 0
        $symbolCount = 0
        foreach ($line in $output) {
            if ($line -match $dllPattern) {
                $dll = $Matches[1]
                $dllCount++
                if ($dll -match $comModulePattern) { $matchesFound += $dll }
            } elseif ($line -match $symbolPattern) {
                $symbol = $Matches[1]
                $symbolCount++
                if ($symbol -match $comFunctionPattern) { $matchesFound += $symbol }
            }
        }
        if ($matchesFound.Count) {
            $details = @($matchesFound | Sort-Object -Unique)
            throw "${fileName} imports COM/OLE boundaries: $($details -join ', ')"
        }
        if (!$dllCount -or !$symbolCount) { throw "dumpbin output was unrecognized or contained no imports for $fileName" }
        Write-Output "${fileName} PASS"
    }
    Write-Output "Product COM/OLE import check: PASS ($($productFiles.Count) files)"
    return
}

$bin = (Resolve-Path -LiteralPath "$PSScriptRoot\..\Bin").Path
$build = (Resolve-Path -LiteralPath $BuildDir).Path
if ($ValidateVulkan -and !(Test-Path -LiteralPath "$LayerDir\VkLayer_khronos_validation.json")) {
    throw "VK_LAYER_KHRONOS_validation unavailable in $LayerDir"
}
if ($CheckMultiScene) {
    if (!$ValidateVulkan) { throw '-CheckMultiScene requires -ValidateVulkan' }
    foreach ($case in 'default', 'pressure') {
        $dir = Join-Path $build "multi-$case"
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        $environment = @{
            VK_LAYER_PATH = $LayerDir
            VK_INSTANCE_LAYERS = 'VK_LAYER_KHRONOS_validation'
            VMAP_TEST_GPU_BUDGET_MB = $case -eq 'pressure' ? '1' : '0'
            VMAP_TEST_GPU_BUDGET_FIRST_FRAME = '180'
            VMAP_TEST_GPU_BUDGET_LAST_FRAME = '240'
        }
        $process = Start-Process -FilePath "$bin\VMapMultiSceneCheck.exe" -WorkingDirectory $bin -WindowStyle Hidden -PassThru `
            -Environment $environment -RedirectStandardError "$dir\stderr.txt" -RedirectStandardOutput "$dir\stdout.txt"
        if (!$process.WaitForExit(180000)) {
            Stop-Process -Id $process.Id -Force
            throw "Multi-scene $case timed out. See $dir"
        }
        Assert-VMapVulkanLog @("$dir\stdout.txt", "$dir\stderr.txt")
        if ($process.ExitCode -ne 0 -or !(Select-String -LiteralPath "$dir\stderr.txt" -Quiet `
                -Pattern '^Multi-scene rendering, replacement and shutdown: PASS ')) {
            throw "Multi-scene $case failed ($($process.ExitCode)). See $dir"
        }
        Write-Output "Multi-scene ${case}: PASS, Vulkan validation clean ($dir)"
    }
    return
}
if (!(Test-Path -LiteralPath "$LayerDir\VkLayer_screenshot.json")) {
    throw "VK_LAYER_LUNARG_screenshot unavailable in $LayerDir"
}
if ($FpsSamples -and !(Test-Path -LiteralPath "$LayerDir\VkLayer_monitor.json")) {
    throw "VK_LAYER_LUNARG_monitor unavailable in $LayerDir"
}
if (($CheckLighting -or $CheckModels -or $DenseFps -or $OversizeFps -or $CheckInstancePages -or $CheckCamera -or $CheckTianditu -or $CheckTerrainLod -or $CheckTerrainView -or $CheckSky -or $SkyFps -or $CheckWeather -or $WeatherFps) -and !(Test-Path -LiteralPath "$bin\VMapEarthLighting.exe")) {
    throw 'Build the Release target VMapEarthLighting before using lighting or reflection checks'
}
if (($CheckTerrainLod -or $CheckTerrainView) -and !(Test-Path -LiteralPath "$LayerDir\VkLayer_api_dump.json")) {
    throw 'Terrain LOD timing requires the Vulkan SDK VkLayer_api_dump.json'
}
if ($ColdTileCache -and !$MeasureFrameTimes) { throw '-ColdTileCache requires -MeasureFrameTimes' }
if ($MeasureFrameTimes -and (!$FpsSamples -or !$Example.Count)) { throw '-MeasureFrameTimes requires positive -FpsSamples and at least one ordinary -Example' }
if ($MeasureFrameTimes -and $MeasureGpuMemory) { throw '-MeasureFrameTimes measures through immediate FPS-run closure; run -MeasureGpuMemory separately' }
if (($DenseFps -or $OversizeFps -or $MeasureGpuMemory -or $MeasureGpuTimes -or $SkyFps -or $WeatherFps) -and !$FpsSamples) { throw 'Benchmarks require a positive -FpsSamples value' }
if ($MeasureGpuTimes -and !$Example.Count -and !$DenseFps -and !$OversizeFps) { throw '-MeasureGpuTimes requires an ordinary -Example, -DenseFps, or -OversizeFps' }
if ($WeatherFrame -and $WeatherFrame -le 30) { throw '-WeatherFrame must be greater than the existing frame 30' }
if ($CheckGfsProfile -and !$CheckGfs) { throw '-CheckGfsProfile requires -CheckGfs' }
if ($CheckGfsProfile -and ($ProfileLongitude -lt -180 -or $ProfileLongitude -gt 180 -or $ProfileLatitude -lt -90 -or $ProfileLatitude -gt 90)) {
    throw '-ProfileLongitude and -ProfileLatitude must be valid geographic coordinates'
}
if ($CheckGfs -and !($CheckWeather -or $CheckWeatherFallback -or $WeatherFps -or ($Example.Count -and $WeatherFrame))) {
    throw '-CheckGfs requires -CheckWeather, -CheckWeatherFallback, -WeatherFps, or selected examples with -WeatherFrame greater than 30'
}
if ($CheckLiveOrbit -and (!$Example.Contains('LoadMap') -or !$WeatherFrame -or $CheckWeatherFallback)) {
    throw '-CheckLiveOrbit requires LoadMap, -WeatherFrame greater than 30, and no -CheckWeatherFallback isolated runs'
}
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
    $pressure = $reclaimed = $regrown = $restored = $false
    foreach ($line in $log) {
        if ($line -match 'Scene GPU budget:.* pressure ([01]) ') {
            $pressure = $Matches[1] -eq '1'
            if ($reclaimed -and !$pressure) { $restored = $true }
        }
        if ($line -notmatch 'Scene reflection storage:') { continue }
        $shrink = $line -match ' reclaim 1 frame \d+'
        if ($line -notmatch 'geometry (\d+) instances (\d+) used (\d+) (\d+) pages (\d+) (\d+) limit (\d+)') {
            throw "Invalid buffer capacity log. See $dir"
        }
        $g, $i, $usedG, $usedI = [long]$Matches[1], [long]$Matches[2], [long]$Matches[3], [long]$Matches[4]
        $gp, $ip, $limit = [int]$Matches[5], [int]$Matches[6], [long]$Matches[7]
        if ($limit -le 0 -or ($expectedLimit -and $limit -ne $expectedLimit) -or
            $gp -ne [math]::Ceiling($usedG / $limit) -or $ip -ne [math]::Ceiling($usedI / $limit) -or
            $g -gt 2 * $limit -or $i -gt 2 * $limit -or $usedG -gt $g -or $usedI -gt $i -or
            (!$shrink -and ($g -lt $geometry -or $i -lt $instances)) -or
            ($shrink -and (!$pressure -or ($g -ge $geometry -and $i -ge $instances))) -or
            ($g -eq $geometry -and $i -eq $instances)) {
            throw "Unexpected page range, incomplete or redundant growth. See $dir"
        }
        if ($shrink) { $reclaimed = $true }
        if ($reclaimed -and $restored -and !$shrink -and ($g -gt $geometry -or $i -gt $instances)) { $regrown = $true }
        $geometry, $instances = $g, $i
        [pscustomobject]@{ Geometry=$g; Instances=$i; UsedGeometry=$usedG; UsedInstances=$usedI; GeometryPages=$gp; InstancePages=$ip; Reclaim=$shrink }
    }
    if (!$geometry) { throw "Missing reflection buffer evidence. See $dir" }
    if ($reclaimed -and $env:VMAP_TEST_GPU_BUDGET_LAST_FRAME -and (!$restored -or !$regrown)) {
        throw "Missing pressure recovery and subsequent reflection page growth. See $dir"
    }
}

function Test-VMapRenderLog([string]$dir, [bool]$checkHdr) {
    if ($ValidateVulkan) { Assert-VMapVulkanLog @("$dir\stdout.txt", "$dir\stderr.txt") }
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

function Test-VMapCamera([string]$dir) {
    $number = '([-+0-9.eE]+)'
    $pattern = '^Camera ground: lon ' + $number + ' lat ' + $number + ' raw ' + $number +
        ' ground ' + $number + ' eye ' + $number + ' near ' + $number + '(?:\s|$)'
    $wheelPattern = '^Camera wheel start: lon ' + $number + ' lat ' + $number + ' eye ' + $number +
        ' distance ' + $number + ' dx ' + $number + ' dy ' + $number + '(?:\s|$)'
    $latest = $null
    $lastGround = $null
    $wheelGesture = $null
    $wheelGestureCount = 0
    $corrected = $false
    $caseCorrected = $false
    $index = 0
    $rows = foreach ($line in (Get-Content -LiteralPath "$dir\stderr.txt")) {
        if ($line -match $pattern) {
            $values = @(1..6 | ForEach-Object { [double]::Parse($Matches[$_], [Globalization.CultureInfo]::InvariantCulture) })
            if ($values | Where-Object { ![double]::IsFinite($_) }) { throw "Nonfinite camera facts. See $dir" }
            $latest = [pscustomobject]@{
                Longitude = $values[0]; Latitude = $values[1]; RawEye = $values[2]
                Ground = $values[3]; Eye = $values[4]; Near = $values[5]
            }
            $lastGround = $latest
            if ($latest.RawEye -lt $latest.Ground + 1.9) { $caseCorrected = $true; $corrected = $true }
        } elseif ($line -match $wheelPattern) {
            $values = @(1..6 | ForEach-Object { [double]::Parse($Matches[$_], [Globalization.CultureInfo]::InvariantCulture) })
            if ($values | Where-Object { ![double]::IsFinite($_) }) { throw "Nonfinite wheel start facts. See $dir" }
            ++$wheelGestureCount
            if ($index -ne 19 -or !$lastGround) { throw "Wheel handler started outside the captured gesture interval. See $dir" }
            $wheelGesture = [pscustomobject]@{
                Longitude = $values[0]; Latitude = $values[1]; Eye = $values[2]
                Distance = $values[3]; DeltaX = $values[4]; DeltaY = $values[5]
                Before = $lastGround
            }
        } elseif ($line -match '^Camera capture: index (\d+) frame (\d+) label (\S+)') {
            $caseIndex, $frame, $label = [int]$Matches[1], [int]$Matches[2], $Matches[3]
            if ($caseIndex -ne $index) { throw "Missing or unordered camera capture $index. See $dir" }
            ++$index
            if ($caseIndex -ne 8) {
                if (!$latest) { throw "No rendered camera facts before $label. See $dir" }
                $clearance = $latest.Eye - $latest.Ground
                if ($clearance -lt 1.98 -or $latest.Near -le 0 -or $latest.Near -ge $clearance -or
                    ($clearance -le 3.1 -and $latest.Near -gt $clearance * 0.3 + 0.01)) {
                    throw "Camera below terrain or foreground clipped at $label. See $dir"
                }
                if ($caseIndex -in 3,4,5,9,17,18,19,20,21 -and $latest.Ground -le 10) { throw "Mountain case did not use elevated terrain at $label. See $dir" }
                if ($caseIndex -eq 10 -and ([math]::Abs($latest.Near - 100) -gt 0.001 -or $clearance -lt 1000000)) {
                    throw "Far view did not restore its clip distance. See $dir"
                }
                if ($caseIndex -in 14,15) {
                    $expectedLon = $caseIndex -eq 14 ? 91.85 : 91.8502
                    if ([math]::Abs($latest.Longitude - $expectedLon) -gt 0.0001 -or [math]::Abs($latest.Latitude + 0.1) -gt 0.0001) {
                        throw "Tracked camera did not follow the moved target at $label. See $dir"
                    }
                }
                [pscustomobject]@{
                    Case = $caseIndex; Frame = $frame; Label = $label
                    Longitude = $latest.Longitude; Latitude = $latest.Latitude
                    RawEye = $latest.RawEye; Ground = $latest.Ground; Eye = $latest.Eye
                    Clearance = $clearance; Near = $latest.Near; Corrected = $caseCorrected
                }
            }
            $latest = $null
            $caseCorrected = $false
        }
    }
    if ($index -ne 22 -or @($rows).Count -ne 21 -or !$corrected) { throw "Incomplete camera correction and mode coverage. See $dir" }
    foreach ($caseIndex in 0,1,2,4,5,11,16) {
        $row = $rows | Where-Object Case -eq $caseIndex
        if ($row.Clearance -gt 3.1 -or $row.Near -gt 1) { throw "Missing close-ground case $caseIndex. See $dir" }
    }
    $wheelStart = $rows | Where-Object Case -eq 18
    $wheelEnd = $rows | Where-Object Case -eq 19
    if ($wheelGestureCount -ne 1 -or !$wheelGesture -or $wheelGesture.Distance -le 0 -or
        $wheelGesture.DeltaX -ne 0 -or $wheelGesture.DeltaY -ne 1 -or
        [math]::Abs($wheelGesture.Longitude - $wheelGesture.Before.Longitude) -gt 0.0001 -or
        [math]::Abs($wheelGesture.Latitude - $wheelGesture.Before.Latitude) -gt 0.0001 -or
        [math]::Abs($wheelGesture.Eye - $wheelGesture.Before.Eye) -gt 0.01) {
        throw "Wheel handler did not start once from the last visible camera pose. See $dir"
    }
    $rawStartEye, $rawStartGround = $wheelStart.RawEye, $wheelStart.Ground
    $wheelOrigin = 'capture raw'
    if ($wheelStart.RawEye -lt $wheelStart.Eye - 0.01) {
        # A stationary underground requested orbit is intentional. Only actual
        # input rebases it. Use that observed orbit with the last event-time
        # terrain datum, which may differ from the earlier capture's mesh.
        $rawStartEye, $rawStartGround = $wheelGesture.Eye, $wheelGesture.Before.Ground
        $wheelOrigin = 'rebased gesture raw'
    }
    $rawClearanceStart = $rawStartEye - $rawStartGround
    $rawClearanceEnd = $wheelEnd.RawEye - $wheelEnd.Ground
    $rawClearanceDelta = $rawClearanceEnd - $rawClearanceStart
    $rawMovement = $wheelEnd.RawEye - $rawStartEye
    if ([math]::Abs($wheelEnd.Ground - $wheelStart.Ground) -gt 0.001 -or
        [math]::Abs($wheelEnd.Ground - $rawStartGround) -gt 0.001) {
        $terrainChanges = @(Get-VMapTerrainApplications (Get-Content -LiteralPath "$dir\stderr.txt" -Raw) | Where-Object {
            $_.Frame -gt $wheelStart.Frame -and $_.Frame -le $wheelEnd.Frame -and
            $_.ChangedChunks -gt 0 -and $_.Vertices -gt 0 -and
            [math]::Abs($_.Longitude - $wheelEnd.Longitude) -lt 0.1 -and
            [math]::Abs($_.Latitude - $wheelEnd.Latitude) -lt 0.1
        })
        if (!$terrainChanges) { throw "Wheel ground changed without an applied terrain mesh in its capture interval. See $dir" }
        # Compare both raw poses against their actual rendered terrain datum.
        $rawMovement = $rawClearanceDelta
    }
    if ($wheelStart.Clearance -gt 3.1 -or $wheelStart.Near -gt 1 -or
        $wheelEnd.Clearance -le $wheelStart.Clearance + 0.1 -or
        $wheelEnd.Clearance -gt $wheelStart.Clearance + 5.0 -or
        $rawMovement -le 0.1 -or
        [math]::Abs($rawClearanceDelta - ($wheelEnd.Clearance - $wheelStart.Clearance)) -gt 0.01) {
        throw "Real mouse wheel did not move the close mountain camera away from the ground. See $dir"
    }
    $wheelEvents = @(Get-Content -LiteralPath "$dir\stderr.txt" | Where-Object { $_ -match '^Camera wheel: pulse 0 sent 1$' })
    if ($wheelEvents.Count -ne 1) { throw "Missing process-local wheel event. See $dir" }
    $early = $rows | Where-Object Case -eq 20
    $settled = $rows | Where-Object Case -eq 21
    if ($settled.Frame - $early.Frame -lt 40 -or [math]::Abs($settled.Eye - $early.Eye) -gt 0.1) {
        throw "Delayed global terrain capture changed the camera or waited too few frames. See $dir"
    }
    $rows | Export-Csv -NoTypeInformation -LiteralPath "$dir\camera.csv"
    Write-Output "Camera rendered checks: 22 captures, 21 three-dimensional ground samples, minimum clearance $([math]::Round(($rows | Measure-Object Clearance -Minimum).Minimum, 4)) m; wheel clearance $([math]::Round($wheelStart.Clearance, 4)) -> $([math]::Round($wheelEnd.Clearance, 4)) m; ground $([math]::Round($wheelStart.Ground, 4)) -> $([math]::Round($wheelEnd.Ground, 4)) m; raw clearance $([math]::Round($rawClearanceStart, 4)) -> $([math]::Round($rawClearanceEnd, 4)) m; origin $wheelOrigin eye $([math]::Round($rawStartEye, 4)) ground $([math]::Round($rawStartGround, 4)) m"
}

function Test-VMapTianditu([string]$dir) {
    $stdout = Get-Content -LiteralPath "$dir\stdout.txt" -Raw
    $stderr = Get-Content -LiteralPath "$dir\stderr.txt" -Raw
    if (($stdout + $stderr) -match '(?i)https?://|(?:[?&]|\b)(?:tk|token|api[_-]?key|authorization)\s*=|\bbearer\s+[a-z0-9._-]+') {
        throw "Tianditu output exposed a URL or credential-like value. See $dir"
    }
    $disabled = $env:VMAP_TEST_TIANDITU_DISABLE -eq '1'
    $offline = !$disabled -and $env:VMAP_TEST_TIANDITU_OFFLINE -eq '1'
    $overlay = $stderr -match '(?m)^Tianditu overlay: first imagery tile served \d+ \d+ \d+\r?$'
    $online = $stderr -match '(?m)^Tianditu: online img_w \d+ \d+ \d+\r?$'
    $cached = $stderr -match '(?m)^Tianditu: cached elv_c \d+ \d+ \d+\r?$'
    $terrainPattern = '^Tianditu terrain: view ([-+0-9.eE]+) ([-+0-9.eE]+) tiles (\d+) samples (\d+) max height change ([-+0-9.eE]+) imagery tiles (\d+)\r?$'
    $terrainChina = $false
    $terrainHimalaya = $false
    $terrainNortheast = $false
    foreach ($line in ($stderr -split "`n")) {
        if ($line -match $terrainPattern) {
            $terrainMatch = $Matches.Clone()
            $lon = [double]::Parse($terrainMatch[1], [Globalization.CultureInfo]::InvariantCulture)
            $lat = [double]::Parse($terrainMatch[2], [Globalization.CultureInfo]::InvariantCulture)
            $usable = [int]$terrainMatch[3] -gt 0 -and [int]$terrainMatch[4] -gt 0 -and [int]$terrainMatch[6] -gt 0
            if ($usable -and [math]::Abs($lon - 116.18) -lt 1 -and [math]::Abs($lat - 31.07) -lt 1) { $terrainChina = $true }
            if ($usable -and [math]::Abs($lon - 87) -lt 1 -and [math]::Abs($lat - 28) -lt 1) { $terrainHimalaya = $true }
            if ($usable -and [math]::Abs($lon - 123) -lt 1 -and [math]::Abs($lat - 52) -lt 1) { $terrainNortheast = $true }
        }
    }
    $terrain = $terrainChina -and $terrainHimalaya -and $terrainNortheast
    if ($disabled) {
        if ($overlay -or $terrainChina -or $terrainHimalaya -or $terrainNortheast -or $online -or $cached) { throw "Disabled Tianditu run unexpectedly reported usable data. See $dir" }
    } elseif (!$overlay -or !$terrain) {
        throw "Missing successful Tianditu overlay and terrain evidence. See $dir"
    }
    if ($offline -and (!$overlay -or !$terrainChina -or !$terrainHimalaya -or !$terrainNortheast -or !$cached -or $online)) {
        throw "Offline Tianditu run did not confirm cached terrain and overlay data at all sites with no online response. See $dir"
    }
    $number = '([-+0-9.eE]+)'
    $groundPattern = '^Camera ground: lon ' + $number + ' lat ' + $number + ' raw ' + $number +
        ' ground ' + $number + ' eye ' + $number + ' near ' + $number + '(?:\s|$)'
    $latest = $null
    $index = 0
    $undergroundEvidence = @{ 2 = $false; 4 = $false }
    $rows = foreach ($line in Get-Content -LiteralPath "$dir\stderr.txt") {
        if ($line -match $groundPattern) {
            $groundMatch = $Matches.Clone()
            $values = @(1..6 | ForEach-Object { [double]::Parse($groundMatch[$_], [Globalization.CultureInfo]::InvariantCulture) })
            if ($values | Where-Object { ![double]::IsFinite($_) }) { throw "Nonfinite Tianditu camera facts. See $dir" }
            $latest = [pscustomobject]@{ Longitude=$values[0]; Latitude=$values[1]; RawEye=$values[2]; Ground=$values[3]; Eye=$values[4]; Near=$values[5] }
            if ($index -in 2,4) {
                $expectedLongitude = $index -eq 2 ? 116.18 : 87.0
                $expectedLatitude = $index -eq 2 ? 31.07 : 28.0
                $sampleClearance = $latest.Eye - $latest.Ground
                if ([math]::Abs($latest.Longitude - $expectedLongitude) -lt 0.1 -and
                    [math]::Abs($latest.Latitude - $expectedLatitude) -lt 0.1 -and
                    $latest.RawEye -lt $latest.Ground + 1.9 -and
                    $sampleClearance -ge 1.98 -and $sampleClearance -le 3.1 -and
                    $latest.Near -gt 0 -and $latest.Near -le 1) {
                    $undergroundEvidence[$index] = $true
                }
            }
        } elseif ($line -match '^Tianditu capture: index (\d+) frame (\d+) label (\S+)\r?$') {
            $caseIndex, $frame, $label = [int]$Matches[1], [int]$Matches[2], $Matches[3]
            if ($caseIndex -ne $index -or !$latest) { throw "Missing ordered Tianditu camera evidence for $label. See $dir" }
            $clearance = $latest.Eye - $latest.Ground
            if ($latest.Near -le 0 -or $latest.Near -ge $clearance -or $clearance -lt 1.98) {
                throw "Tianditu camera is below terrain or clipped at $label. See $dir"
            }
            if ($caseIndex -in 2,4 -and ($clearance -gt 3.1 -or $latest.Near -gt 1 -or !$undergroundEvidence[$caseIndex])) {
                throw "Tianditu near-ground request was not corrected at $label. See $dir"
            }
            if ($disabled -and $caseIndex -in 2,4) {
                $expectedGround = $caseIndex -eq 2 ? 1391.01 : 5379.93
                if ([math]::Abs($latest.Ground - $expectedGround) -gt 2.0) {
                    throw "Disabled Tianditu view ground $($latest.Ground) m differs from the original DEM reference $expectedGround m at $label. See $dir"
                }
            }
            if ($caseIndex -eq 6 -and ([math]::Abs($latest.Longitude - 123) -gt 0.1 -or [math]::Abs($latest.Latitude - 52) -gt 0.1 -or $latest.Ground -lt 10)) {
                throw "Tianditu northeast terrain camera did not reach the requested local view. See $dir"
            }
            [pscustomobject]@{ Case=$caseIndex; Frame=$frame; Label=$label; Longitude=$latest.Longitude; Latitude=$latest.Latitude; Ground=$latest.Ground; Eye=$latest.Eye; Clearance=$clearance; Near=$latest.Near }
            ++$index
            $latest = $null
        }
    }
    if ($index -ne 7 -or @($rows).Count -ne 7) { throw "Expected seven Tianditu camera samples. See $dir" }
    $rows | Export-Csv -NoTypeInformation -LiteralPath "$dir\tianditu-camera.csv"
    Write-Output "Tianditu rendered checks: 7 captures, 7 camera-ground samples, minimum clearance $([math]::Round(($rows | Measure-Object Clearance -Minimum).Minimum, 4)) m; overlay and terrain evidence verified"
}

function Get-VMapTerrainApplications([string]$logText) {
    $number = '([-+0-9.eE]+)'
    $applyPattern = '^Tianditu terrain apply: frame (\d+) generation (\d+) view ' + $number + ' ' + $number +
        ' request image (\d+) terrain (\d+) effective image (\d+) terrain (\d+) base cache ([01])(?: geometry cache ([01]))? changed chunks (\d+) vertices (\d+)\s*$'
    $applied = @(
        foreach ($line in ($logText -split "`n")) {
            if ($line -match $applyPattern) {
                $m = $Matches.Clone()
                [pscustomobject]@{ Frame=[int]$m[1]; Generation=[long]$m[2]; Longitude=[double]::Parse($m[3], [Globalization.CultureInfo]::InvariantCulture); Latitude=[double]::Parse($m[4], [Globalization.CultureInfo]::InvariantCulture); RequestImage=[int]$m[5]; RequestTerrain=[int]$m[6]; Image=[int]$m[7]; Terrain=[int]$m[8]; CacheHit=([int]$m[9] -eq 1); GeometryCacheHit=($m[10] -eq '1' ? $true : $m[10] -eq '0' ? $false : $null); ChangedChunks=[int]$m[11]; Vertices=[int]$m[12] }
            }
        }
    )
    return $applied
}

function Get-VMapPresentCalls([string]$dumpPath) {
    $present = [Collections.Generic.List[object]]::new()
    $idleFrame = -1
    $callThread = -1
    $callFrame = -1
    $callTime = -1L
    foreach ($line in [IO.File]::ReadLines($dumpPath)) {
        if ($line -match '^Thread (\d+), Frame (\d+), Time (\d+) us:\r?$') {
            $callThread = [int]$Matches[1]
            $callFrame = [int]$Matches[2]
            $callTime = [long]$Matches[3]
        } elseif ($line.StartsWith('vkDeviceWaitIdle(') -and $present.Count) {
            $idleFrame = $callFrame
        } elseif ($line.StartsWith('vkCreateSwapchainKHR(')) {
            # VSG waits for the device when rebuilding a stale swapchain.
            $idleFrame = -1
        } elseif ($callFrame -ge 0 -and $line -match '^vkQueuePresentKHR\(queue, pPresentInfo\) returns VkResult VK_SUCCESS \(0\):\r?$') {
            if ($idleFrame -ge 0) {
                throw "Unexpected vkDeviceWaitIdle between ordinary presents at frame $idleFrame. See $dumpPath"
            }
            $present.Add([pscustomobject]@{ Thread=$callThread; Frame=$callFrame; TimeUs=$callTime })
            $callFrame = -1
            $callTime = -1L
        }
    }
    return $present
}

function Get-VMapNativePresents([string]$path) {
    $samples = [Collections.Generic.List[object]]::new()
    $beginCount = -1
    $endCount = -1
    $inside = $false
    foreach ($line in [IO.File]::ReadLines($path)) {
        if ($line -match '^VMap frame times: begin count (\d+) overflow ([01])\r?$') {
            if ($beginCount -ge 0 -or $Matches[2] -ne '0') { throw "Repeated or overflowed native frame timing. See $path" }
            $beginCount = [int]$Matches[1]
            $inside = $true
        } elseif ($line -match '^VMap present: frame (\d+) time_us (\d+)\r?$') {
            if (!$inside) { throw "Native present outside its completed capture block. See $path" }
            $frame, $time = [long]$Matches[1], [long]$Matches[2]
            if ($samples.Count -gt 0 -and ($frame -ne $samples[-1].Frame + 1 -or $time -le $samples[-1].TimeUs)) {
                throw "Missing, unordered, or nonmonotonic native present at frame $frame. See $path"
            }
            $samples.Add([pscustomobject]@{ Thread='render-thread'; Frame=$frame; TimeUs=$time })
        } elseif ($line -match '^VMap frame times: end count (\d+) overflow ([01])\r?$') {
            if (!$inside -or $Matches[2] -ne '0') { throw "Incomplete or overflowed native frame timing. See $path" }
            $endCount = [int]$Matches[1]
            $inside = $false
        }
    }
    if ($inside -or $beginCount -lt 2 -or $endCount -ne $beginCount -or $samples.Count -ne $beginCount) {
        throw "Missing or incomplete native present timestamps; use a DLL with VMAP_TEST_FRAME_TIMES support. See $path"
    }
    return $samples
}

function Get-VMapFrameIntervals([object[]]$presents) {
    if ($presents.Count -lt 2) { throw 'Frame timing requires at least two successful Vulkan presents' }
    # One presenting thread owns the ordinary example's main swapchain. Ignore
    # other threads and duplicate frame numbers before forming adjacent intervals.
    $main = $presents | Group-Object Thread | Sort-Object Count -Descending | Select-Object -First 1
    $ordered = @($main.Group | Sort-Object Frame,TimeUs | Group-Object Frame | ForEach-Object { $_.Group[0] } | Sort-Object Frame)
    if ($ordered.Count -lt 2) { throw 'Main presenting thread has too few distinct frames' }
    for ($i=1; $i -lt $ordered.Count; ++$i) {
        $previous=$ordered[$i-1]; $current=$ordered[$i]
        if ($current.TimeUs -le $previous.TimeUs) { throw "Nonmonotonic main-present timestamp at frame $($current.Frame)" }
        $startMs=($previous.TimeUs-$ordered[0].TimeUs)/1000.0
        [pscustomobject]@{ Thread=$current.Thread; PreviousFrame=$previous.Frame; Frame=$current.Frame;
            StartMs=$startMs; ElapsedMs=($current.TimeUs-$ordered[0].TimeUs)/1000.0;
            Phase=($startMs -lt 4000 ? 'first-4s' : 'steady'); IntervalMs=($current.TimeUs-$previous.TimeUs)/1000.0 }
    }
}

function Write-VMapFrameTimeSummary([object[]]$rows, [string]$label) {
    foreach ($window in 'all','first-4s','steady') {
        $subset = @($rows | Where-Object { $window -eq 'all' -or $_.Phase -eq $window })
        if (!$subset.Count) { Write-Output "$label $window presents: no intervals"; continue }
        $sorted = @($subset.IntervalMs | Sort-Object)
        $slowest = $subset | Sort-Object IntervalMs -Descending | Select-Object -First 1
        $mean=($subset | Measure-Object IntervalMs -Average).Average
        $over50=@($subset | Where-Object IntervalMs -gt 50).Count
        Write-Output ("{0} {1} presents: {2} intervals; mean {3:F3} ms, P95 {4:F3} ms, max {5:F3} ms at frame {6}, >50 ms {7}" -f
            $label,$window,$subset.Count,$mean,$sorted[[math]::Ceiling(.95*$sorted.Count)-1],$slowest.IntervalMs,$slowest.Frame,$over50)
    }
}

function Get-VMapGpuTimes([string]$path, [int]$fpsSampleCount) {
    $rows = [Collections.Generic.List[object]]::new()
    $beginCount = $endCount = -1
    $inside = $false
    $period = 0.0
    $bits = 0
    foreach ($line in [IO.File]::ReadAllLines($path)) {
        if ($line -match '^VMap gpu times: begin count (\d+) overflow ([01]) supported ([01]) submitted (\d+) invalid (\d+) bits (\d+) period_ns (\S+) scope main-command-graph\r?$') {
            if ($inside -or $beginCount -ge 0) { throw "Repeated GPU timing block. See $path" }
            $beginCount = [int]$Matches[1]
            $submitted = [long]$Matches[4]
            $bits = [int]$Matches[6]
            $period = [double]::Parse($Matches[7], [Globalization.CultureInfo]::InvariantCulture)
            if ($Matches[3] -ne '1') { throw "Graphics queue does not support usable Vulkan timestamps. See $path" }
            if ($Matches[2] -ne '0' -or $Matches[5] -ne '0' -or $submitted -ne $beginCount -or
                $bits -lt 1 -or $bits -gt 64 -or ![double]::IsFinite($period) -or $period -le 0) {
                throw "Overflowed, unavailable, ambiguous, or invalid GPU timing results. See $path"
            }
            $inside = $true
        } elseif ($line -match '^VMap gpu: frame (\d+) submit_us (\d+) ticks (\d+) ms (\S+)\r?$') {
            if (!$inside) { throw "GPU sample outside its timing block. See $path" }
            $frame, $submitUs, $ticks = [ulong]$Matches[1], [long]$Matches[2], [ulong]$Matches[3]
            $ms = [double]::Parse($Matches[4], [Globalization.CultureInfo]::InvariantCulture)
            $expected = [double]$ticks * $period / 1e6
            if (!$ticks -or ![double]::IsFinite($ms) -or $ms -le 0 -or
                ($bits -lt 64 -and [double]$ticks -ge [math]::Pow(2,$bits)) -or
                [math]::Abs($ms - $expected) -gt [math]::Max(1e-8, $expected * 1e-9) -or
                ($rows.Count -gt 0 -and ($frame -le $rows[-1].Frame -or $submitUs -le $rows[-1].SubmitUs))) {
                throw "Invalid, duplicate, or unordered GPU sample at frame $frame. See $path"
            }
            # Submit time labels warmup only; the GPU duration comes solely from
            # two device timestamps, never CPU intervals or present return times.
            $rows.Add([pscustomobject]@{ Frame=$frame; SubmitUs=$submitUs; Phase=($submitUs -lt 4000000 ? 'first-4s' : 'steady');
                GpuTicks=$ticks; TimestampPeriodNs=$period; TimestampValidBits=$bits; GpuMs=$ms; Scope='main-command-graph' })
        } elseif ($line -match '^VMap gpu times: end count (\d+) overflow ([01])\r?$') {
            if (!$inside -or $Matches[2] -ne '0') { throw "Incomplete or overflowed GPU timing. See $path" }
            $endCount = [int]$Matches[1]
            $inside = $false
        } elseif ($line.StartsWith('VMap gpu')) {
            throw "Malformed GPU timing record. See $path"
        }
    }
    if ($inside -or $beginCount -ne $endCount -or $rows.Count -ne $beginCount -or
        $rows.Count -lt [math]::Max(100, $fpsSampleCount * 10) -or
        @($rows | Where-Object Phase -eq 'steady').Count -lt [math]::Max(30, $fpsSampleCount * 5)) {
        throw "Missing, incomplete, or too few GPU timestamps; use VMAP_TEST_GPU_TIMES support and a longer -FpsSamples run. See $path"
    }
    return $rows
}

function Write-VMapGpuTimeSummary([object[]]$rows, [string]$label) {
    foreach ($phase in 'all','first-4s','steady') {
        $subset = @($rows | Where-Object { $phase -eq 'all' -or $_.Phase -eq $phase })
        if (!$subset.Count) { throw "$label GPU timing lacks $phase samples" }
        $sorted = @($subset.GpuMs | Sort-Object)
        $mean = ($subset | Measure-Object GpuMs -Average).Average
        Write-Output ("{0} GPU main-command-graph {1}: {2} frames; mean {3:F3} ms, P95 {4:F3} ms, max {5:F3} ms" -f
            $label,$phase,$subset.Count,$mean,$sorted[[math]::Ceiling(.95*$sorted.Count)-1],$sorted[-1])
    }
    Write-Output "$label GPU scope: main graph including HDR/HUD and existing dependency waits; separate transfers, independent shadow graph, and presentation are outside the timestamp pair."
}

function Test-VMapTerrainLod([string]$dir) {
    $number = '([-+0-9.eE]+)'
    $groundPattern = '^Camera ground: lon ' + $number + ' lat ' + $number + ' raw ' + $number +
        ' ground ' + $number + ' eye ' + $number + ' near ' + $number + '(?:\s|$)'
    $latest = $null
    $index = 0
    $rows = foreach ($line in Get-Content -LiteralPath "$dir\stderr.txt") {
        if ($line -match $groundPattern) {
            $groundMatch = $Matches.Clone()
            $values = @(1..6 | ForEach-Object { [double]::Parse($groundMatch[$_], [Globalization.CultureInfo]::InvariantCulture) })
            if ($values | Where-Object { ![double]::IsFinite($_) }) { throw "Nonfinite terrain LOD camera facts. See $dir" }
            $latest = [pscustomobject]@{ Longitude=$values[0]; Latitude=$values[1]; RawEye=$values[2]; Ground=$values[3]; Eye=$values[4]; Near=$values[5] }
        } elseif ($line -match '^Terrain LOD capture: index (\d+) frame (\d+) label (\S+)\r?$') {
            $caseIndex, $frame, $label = [int]$Matches[1], [int]$Matches[2], $Matches[3]
            if ($caseIndex -ne $index -or !$latest) { throw "Missing ordered terrain LOD camera sample at $label. See $dir" }
            $clearance = $latest.Eye - $latest.Ground
            if ($latest.Near -le 0 -or $latest.Near -ge $clearance -or $clearance -lt 1.98) {
                throw "Terrain LOD camera is below ground or clipped at $label. See $dir"
            }
            if ($caseIndex -eq 2 -and ($clearance -lt 100 -or $clearance -gt 250)) {
                throw "Terrain LOD close view is not 100-250 m above rendered terrain. See $dir"
            }
            if ($caseIndex -in 4,5,6 -and $clearance -lt 10000) {
                throw "Terrain LOD cross-tile camera is not above the regional terrain at $label. See $dir"
            }
            if ($caseIndex -eq 5 -and [math]::Abs($latest.Longitude - 115.3125) -gt 0.1) {
                throw "Terrain LOD camera missed the 115.3125 degree regional boundary. See $dir"
            }
            [pscustomobject]@{ Case=$caseIndex; Frame=$frame; Label=$label; Longitude=$latest.Longitude; Latitude=$latest.Latitude; Ground=$latest.Ground; Eye=$latest.Eye; Clearance=$clearance; Near=$latest.Near }
            ++$index
            $latest = $null
        }
    }
    if ($index -ne 8 -or @($rows).Count -ne 8) { throw "Expected eight terrain LOD camera samples. See $dir" }
    $rows | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-lod-captures.csv"
    $dumpPath = "$dir\vulkan-apidump.txt"
    if (!(Test-Path -LiteralPath $dumpPath)) { throw "Vulkan API dump was not written. See $dir" }
    $presentCalls = @(Get-VMapPresentCalls $dumpPath)
    if ($presentCalls.Count -lt 100) { throw "API dump has too few successful present timestamps ($($presentCalls.Count)). See $dir" }
    $captureFrames = @($rows | ForEach-Object { [int]$_.Frame })
    $timings = foreach ($i in 1..($presentCalls.Count - 1)) {
        $previous = $presentCalls[$i - 1]
        $current = $presentCalls[$i]
        if ($current.TimeUs -le $previous.TimeUs -or $captureFrames -contains $current.Frame -or $captureFrames -contains $previous.Frame) { continue }
        $phase = $null
        for ($caseIndex = 1; $caseIndex -lt $rows.Count; ++$caseIndex) {
            if ($current.Frame -gt $rows[$caseIndex - 1].Frame -and $current.Frame -lt $rows[$caseIndex].Frame) {
                $phase = $rows[$caseIndex].Label
                break
            }
        }
        if ($phase -in 'area-boundary-west','tile-pan-west') {
            [pscustomobject]@{ Phase=$phase; Frame=$current.Frame; IntervalMs=($current.TimeUs - $previous.TimeUs) / 1000.0 }
        }
    }
    if (@($timings).Count -lt 100) { throw "Too few unperturbed cross-region present intervals. See $dir" }
    $timings | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-lod-frames.csv"
    $sorted = @($timings.IntervalMs | Sort-Object)
    $p95 = $sorted[[math]::Ceiling(0.95 * $sorted.Count) - 1]
    $maximum = ($timings | Measure-Object -Property IntervalMs -Maximum).Maximum
    $over50 = @($timings | Where-Object IntervalMs -gt 50).Count
    $over100 = @($timings | Where-Object IntervalMs -gt 100).Count
    Write-Output ("Terrain LOD cross-region presents: {0} intervals; P95 {1:F3} ms, slowest {2:F3} ms, >50 ms {3}, >100 ms {4}; screenshot frames excluded" -f `
        $timings.Count, $p95, $maximum, $over50, $over100)
    $logText = (Get-Content -LiteralPath "$dir\stderr.txt" -Raw) + "`n" + (Get-Content -LiteralPath "$dir\stdout.txt" -Raw)
    $lodPattern = '^Tianditu LOD: frame (\d+) selected image (\d+) terrain (\d+) clearance ' + $number +
        ' view ' + $number + ' ' + $number + ' viewport (\d+) (\d+)\s*$'
    $selected = @(
        foreach ($line in ($logText -split "`n")) {
            if ($line -match $lodPattern) {
                $m = $Matches.Clone()
                [pscustomobject]@{ Frame=[int]$m[1]; Image=[int]$m[2]; Terrain=[int]$m[3]; Clearance=[double]::Parse($m[4], [Globalization.CultureInfo]::InvariantCulture); Longitude=[double]::Parse($m[5], [Globalization.CultureInfo]::InvariantCulture); Latitude=[double]::Parse($m[6], [Globalization.CultureInfo]::InvariantCulture); Width=[int]$m[7]; Height=[int]$m[8] }
            }
        }
    )
    $applied = @(Get-VMapTerrainApplications $logText)
    if ($selected.Count -lt 2 -or $applied.Count -lt 8) {
        throw "New terrain LOD diagnostics are missing; expected selection changes and all eight applied views. See $dir"
    }
    if (@($selected | Where-Object { $_.Image -lt 0 -or $_.Image -gt 18 -or $_.Terrain -lt 0 -or $_.Terrain -gt 12 -or $_.Width -le 0 -or $_.Height -le 0 }).Count) {
        throw "Terrain LOD selection has an invalid level or viewport. See $dir"
    }
    $nearSelections = @($selected | Where-Object { $_.Frame -gt $rows[1].Frame -and $_.Frame -lt $rows[2].Frame -and [math]::Abs($_.Longitude - 116.18) -lt 0.1 -and [math]::Abs($_.Latitude - 31.07) -lt 0.1 -and $_.Clearance -ge 100 -and $_.Clearance -le 250 })
    if (!$nearSelections -or !($nearSelections | Where-Object { $_.Image -eq 18 -and $_.Terrain -eq 12 })) {
        throw "Near-ground view did not select the verified maximum image 18 and terrain 12 levels. See $dir"
    }
    if (@($selected.Image | Select-Object -Unique).Count -lt 2 -or @($selected.Terrain | Select-Object -Unique).Count -lt 2) {
        throw "Terrain LOD never changed image and terrain levels across camera heights. See $dir"
    }
    $expectedLongitudes = @(116.18,116.18,116.18,116.18,116.65,115.3125,114.8,116.18)
    $appliedByStage = @()
    for ($stage = 0; $stage -lt 8; ++$stage) {
        $from = $stage -eq 0 ? 0 : $rows[$stage - 1].Frame
        $to = $rows[$stage].Frame
        $candidates = @($applied | Where-Object { $_.Frame -ge $from -and $_.Frame -le $to -and [math]::Abs($_.Longitude - $expectedLongitudes[$stage]) -lt 0.1 -and [math]::Abs($_.Latitude - 31.07) -lt 0.1 })
        if (!$candidates) { throw "No completed terrain application matched stage $($rows[$stage].Label) and its camera position. See $dir" }
        $appliedByStage += $candidates[-1]
    }
    if ($appliedByStage[2].Image -ne 18 -or $appliedByStage[2].Terrain -ne 12) {
        throw "Near-ground image and terrain were not applied together at levels 18/12. See $dir"
    }
    if ($appliedByStage[7].Image -ne $appliedByStage[0].Image -or $appliedByStage[7].Terrain -ne $appliedByStage[0].Terrain) {
        throw "Returning to the initial viewpoint did not restore its effective LOD levels. See $dir"
    }
    if ($null -ne $appliedByStage[7].GeometryCacheHit -and !$appliedByStage[7].GeometryCacheHit) {
        throw "Returning to the initial viewpoint did not reuse its compatible terrain geometry. See $dir"
    }
    if (!(($applied | Where-Object Frame -ge $rows[4].Frame | Where-Object ChangedChunks -gt 0 | Where-Object Vertices -gt 0).Count)) {
        throw "Cross-tile view changes did not apply changed terrain chunks. See $dir"
    }
    $selected | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-lod-selection.csv"
    $applied | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-lod-applied.csv"
    $nearPpm = "$dir\$($rows[2].Frame).ppm"
    $nearImage = Get-VMapRgbPpm $nearPpm
    $ppmBytes, $cursor = $nearImage.Bytes, $nearImage.Offset
    $width, $height = $nearImage.Width, $nearImage.Height
    $gradient = 0.0
    $gradientCount = 0
    for ($y = [int]($height * 0.2); $y -lt [int]($height * 0.8); ++$y) {
        for ($x = [int]($width * 0.2); $x -lt [int]($width * 0.8); ++$x) {
            $p = $cursor + 3 * ($y * $width + $x)
            $current = Get-Rec709 $ppmBytes[$p] $ppmBytes[$p + 1] $ppmBytes[$p + 2]
            foreach ($offset in 1, $width) {
                $q = $p + 3 * $offset
                $adjacent = Get-Rec709 $ppmBytes[$q] $ppmBytes[$q + 1] $ppmBytes[$q + 2]
                $gradient += [math]::Abs($adjacent - $current)
                ++$gradientCount
            }
        }
    }
    $texture = $gradient / $gradientCount
    Write-Output ("Terrain LOD near-image center texture gradient: {0:F4} / 255" -f $texture)
    if ($texture -le 0.08) { throw "Near-ground image center remains too blurred to show actual surface texture. See $nearPpm" }
    Remove-Item -LiteralPath $dumpPath
    Write-Output "Terrain LOD camera sequence: 8 captures, 8 camera-ground samples; capture, frame timing, selection, and applied-level CSVs retained"
}



function Get-VMapRgbPpm([string]$path) {
    $bytes = [IO.File]::ReadAllBytes($path)
    $cursor = 0
    $tokens = [Collections.Generic.List[string]]::new()
    while ($tokens.Count -lt 4) {
        while ($cursor -lt $bytes.Length -and $bytes[$cursor] -in 9,10,13,32) { ++$cursor }
        if ($cursor -ge $bytes.Length) { throw "Truncated screenshot header: $path" }
        if ($bytes[$cursor] -eq 35) {
            while ($cursor -lt $bytes.Length -and $bytes[$cursor] -ne 10) { ++$cursor }
            continue
        }
        $start = $cursor
        while ($cursor -lt $bytes.Length -and $bytes[$cursor] -notin 9,10,13,32) { ++$cursor }
        $tokens.Add([Text.Encoding]::ASCII.GetString($bytes, $start, $cursor-$start))
    }
    if ($cursor+1 -lt $bytes.Length -and $bytes[$cursor] -eq 13 -and $bytes[$cursor+1] -eq 10) { $cursor += 2 }
    else { ++$cursor }
    $width, $height, $maximum = [int]$tokens[1], [int]$tokens[2], [int]$tokens[3]
    if ($tokens[0] -ne 'P6' -or $maximum -ne 255 -or $width -le 0 -or $height -le 0 -or
        $bytes.Length -ne $cursor + 3*$width*$height) { throw "Invalid RGB screenshot: $path" }
    return [pscustomobject]@{ Bytes=$bytes; Offset=$cursor; Width=$width; Height=$height }
}

function Test-VMapTerrainView([string]$dir) {
    $number = '([-+0-9.eE]+)'
    $focusPattern = '^Tianditu focus: frame (\d+) eye ' + $number + ' ' + $number +
        ' fine ' + $number + ' ' + $number + ' level (\d+) coarse ' + $number + ' ' + $number + ' level (\d+) hits (\d+) distance ' + $number + ' vfov ' + $number + ' pixels (\d+)\s*$'
    $visiblePattern = '^Tianditu visible: frame (\d+) fine ' + $number + ' ' + $number + ' level (\d+) tiles (\d+)\s*$'
    $reusePattern = $visiblePattern.Replace('Tianditu visible:', 'Tianditu reuse:')
    $groundPattern = '^Camera ground: lon ' + $number + ' lat ' + $number + ' raw ' + $number +
        ' ground ' + $number + ' eye ' + $number + ' near ' + $number + '(?:\s|$)'
    $focus = [Collections.Generic.List[object]]::new()
    $visible = [Collections.Generic.List[object]]::new()
    $reuse = [Collections.Generic.List[object]]::new()
    $captures = [Collections.Generic.List[object]]::new()
    $latestGround = $null
    $stage = -1
    foreach ($line in Get-Content -LiteralPath "$dir\stderr.txt") {
        if ($line -match '^Terrain view start: index (\d+) ') {
            $stage = [int]$Matches[1]
        } elseif ($line -match $groundPattern) {
            $m = $Matches.Clone()
            $v = @(1..6 | ForEach-Object { [double]::Parse($m[$_], [Globalization.CultureInfo]::InvariantCulture) })
            $latestGround = [pscustomobject]@{ Longitude=$v[0]; Latitude=$v[1]; Ground=$v[3]; Eye=$v[4]; Near=$v[5] }
        } elseif ($line -match $focusPattern) {
            $m = $Matches.Clone()
            $v = @(2,3,4,5,7,8 | ForEach-Object { [double]::Parse($m[$_], [Globalization.CultureInfo]::InvariantCulture) })
            $focus.Add([pscustomobject]@{ Stage=$stage; Frame=[int]$m[1]; EyeLongitude=$v[0]; EyeLatitude=$v[1]; Longitude=$v[2]; Latitude=$v[3]; Level=[int]$m[6]; CoarseLongitude=$v[4]; CoarseLatitude=$v[5]; CoarseLevel=[int]$m[9]; Hits=[int]$m[10]; Distance=[double]::Parse($m[11], [Globalization.CultureInfo]::InvariantCulture); VerticalFov=[double]::Parse($m[12], [Globalization.CultureInfo]::InvariantCulture); Pixels=[int]$m[13] })
        } elseif ($line -match $visiblePattern) {
            $m = $Matches.Clone()
            $visible.Add([pscustomobject]@{ Stage=$stage; Frame=[int]$m[1]; Longitude=[double]::Parse($m[2], [Globalization.CultureInfo]::InvariantCulture); Latitude=[double]::Parse($m[3], [Globalization.CultureInfo]::InvariantCulture); Level=[int]$m[4]; Tiles=[int]$m[5] })
        } elseif ($line -match $reusePattern) {
            $m = $Matches.Clone()
            $reuse.Add([pscustomobject]@{ Stage=$stage; Frame=[int]$m[1]; Longitude=[double]::Parse($m[2], [Globalization.CultureInfo]::InvariantCulture); Latitude=[double]::Parse($m[3], [Globalization.CultureInfo]::InvariantCulture); Level=[int]$m[4]; Tiles=[int]$m[5] })
        } elseif ($line -match '^Terrain view capture: index (\d+) frame (\d+) label (\S+)\r?$') {
            $captures.Add([pscustomobject]@{ Case=[int]$Matches[1]; Frame=[int]$Matches[2]; Label=$Matches[3]; Ground=$latestGround })
        }
    }
    # Export first so baseline DLLs without the new diagnostics retain comparison evidence.
    $focus | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-focus.csv"
    $visible | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-visible.csv"
    $reuse | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-reuse.csv"
    $captures | Select-Object Case,Frame,Label,@{n='Longitude';e={$_.Ground.Longitude}},@{n='Latitude';e={$_.Ground.Latitude}},@{n='Eye';e={$_.Ground.Eye}},@{n='Ground';e={$_.Ground.Ground}} |
        Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-captures.csv"
    $dumpPath = "$dir\vulkan-apidump.txt"
    if (!(Test-Path -LiteralPath $dumpPath)) { throw "Terrain view Vulkan API dump is missing. See $dir" }
    $present = @(Get-VMapPresentCalls $dumpPath)
    $present | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-presents.csv"
    $allViewIntervals = @(Get-VMapFrameIntervals $present)
    $frames = @($captures.Frame) + @(1264,1268,1272)
    $timings = @(
        for ($i = 1; $i -lt $present.Count; ++$i) {
            $a=$present[$i-1]; $b=$present[$i]
            if ($b.TimeUs -le $a.TimeUs -or $frames -contains $a.Frame -or $frames -contains $b.Frame) { continue }
            $phase = @($captures | Where-Object Frame -ge $b.Frame | Select-Object -First 1)
            if ($phase) { [pscustomobject]@{ Phase=$phase[0].Label; Frame=$b.Frame; IntervalMs=($b.TimeUs-$a.TimeUs)/1000.0 } }
        }
    )
    $timings | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-frames.csv"
    $unperturbed = @($allViewIntervals | Where-Object { $frames -notcontains $_.Frame -and $frames -notcontains $_.PreviousFrame })
    $unperturbed | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-startup-frames.csv"
    Write-VMapFrameTimeSummary $unperturbed 'Terrain view non-screenshot'

    foreach ($group in ($timings | Group-Object Phase)) {
        $sorted = @($group.Group.IntervalMs | Sort-Object)
        Write-Output ("Terrain view {0}: {1} present intervals; P95 {2:F3} ms, max {3:F3} ms; screenshot frames excluded" -f $group.Name,$sorted.Count,$sorted[[math]::Ceiling(.95*$sorted.Count)-1],$sorted[-1])
    }
    if ($captures.Count -ne 5 -or @($timings).Count -lt 100) { throw "Terrain view needs five captures and sufficient present intervals. See $dir" }
    if (!$focus.Count -or !$visible.Count) { throw "Terrain view focus/visible diagnostics missing; baseline screenshots and timing CSVs retained. See $dir" }
    $renderHeights = @(
        foreach ($line in Get-Content -LiteralPath "$dir\stdout.txt") {
            if ($line -match '^frame \d+ .* image=\d+x(\d+) expected=') { [int]$Matches[1] }
        }
    )
    if ($renderHeights.Count -ne 5 -or @($renderHeights | Select-Object -Unique).Count -ne 1) {
        throw "Terrain view projection verification needs five screenshots at one viewport resolution. See $dir"
    }
    $previousLevel = 0
    foreach ($sample in $focus) {
        if (![double]::IsFinite($sample.Distance) -or $sample.Distance -le 0 -or
            ![double]::IsFinite($sample.VerticalFov) -or $sample.VerticalFov -lt .1 -or
            $sample.VerticalFov -gt 2.8 -or $sample.Pixels -ne $renderHeights[0] -or $sample.Level -lt 1 -or $sample.Level -gt 18) {
            throw "Terrain view focus has invalid projection facts. See $dir"
        }
        $mpp = 2 * [math]::Max(1, $sample.Distance) * [math]::Tan($sample.VerticalFov / 2) / $sample.Pixels
        $scale = [math]::Log2(40075016.6856 * [math]::Max(.087, [math]::Cos($sample.Latitude * [math]::PI / 180)) / (256 * $mpp))
        $scale = [math]::Clamp($scale, 1, 18)
        $expected = [int][math]::Floor($scale + .5)
        if ($previousLevel -ge 1 -and [math]::Abs($scale - $previousLevel) -lt .85) { $expected = $previousLevel }
        # The initial sample may inherit a selection made before diagnostics started.
        $initialHysteresis = $previousLevel -eq 0 -and [math]::Abs($scale - $sample.Level) -lt .85
        if ($sample.Level -ne $expected -and !$initialHysteresis) {
            throw "Terrain view focus level $($sample.Level) disagrees with distance/FOV/pixel level $expected at frame $($sample.Frame). See $dir"
        }
        $sample | Add-Member -NotePropertyName MetresPerPixel -NotePropertyValue $mpp
        $sample | Add-Member -NotePropertyName ContinuousLevel -NotePropertyValue $scale
        $sample | Add-Member -NotePropertyName ExpectedLevel -NotePropertyValue $expected
        $previousLevel = $sample.Level
    }
    $focus | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-focus.csv"
    $initialNorth = $null
    $initialEast = $null
    $latencies = [Collections.Generic.List[object]]::new()
    for ($i=0; $i -lt 5; ++$i) {
        $capture=$captures[$i]
        $ground=$capture.Ground
        if ($capture.Case -ne $i -or !$ground -or ![double]::IsFinite($ground.Eye) -or
            [math]::Abs($ground.Eye-1590) -gt 2 -or ($ground.Eye-$ground.Ground) -lt 100 -or
            ($ground.Eye-$ground.Ground) -gt 250 -or $ground.Near -le 0 -or $ground.Near -ge ($ground.Eye-$ground.Ground)) {
            throw "Terrain view camera height/clearance invalid at $($capture.Label). See $dir"
        }
        if ([math]::Abs($ground.Longitude-116.18)*95400 -gt 3 -or [math]::Abs($ground.Latitude-31.07)*111000 -gt 3) {
            throw "Terrain view in-place rotation moved its eye more than 3 m. See $dir"
        }
        $from = $i -eq 0 ? 0 : $captures[$i-1].Frame
        $candidates = @($focus | Where-Object {
            $east=($_.Longitude-$_.EyeLongitude)*95400; $north=($_.Latitude-$_.EyeLatitude)*111000
            $forward= ($i -in 1,4) ? $east : ($i -eq 2 ? -$north : $north)
            $_.Stage -eq $i -and $_.Frame -ge $from -and $_.Frame -le $capture.Frame -and $_.Hits -gt 0 -and
                $forward -gt 20 -and
                [math]::Abs($_.EyeLongitude-116.18)*95400 -le 3 -and [math]::Abs($_.EyeLatitude-31.07)*111000 -le 3
        })
        $first = $null
        foreach ($v in ($visible | Where-Object { $_.Stage -eq $i -and $_.Frame -ge $from -and $_.Frame -le $capture.Frame -and $_.Tiles -gt 0 } | Sort-Object Frame)) {
            $match = @($candidates | Where-Object { $_.Frame -le $v.Frame -and $_.Level -eq $v.Level -and
                [math]::Abs($_.Longitude-$v.Longitude) -lt .00005 -and [math]::Abs($_.Latitude-$v.Latitude) -lt .00005 } | Select-Object -Last 1)
            if ($match) { $first=$v; break }
        }
        if (!$first) { throw "No projection-verified forward focus followed by matching visible imagery at $($capture.Label). See $dir" }
        if ($i -eq 0) {
            # Compare cache restoration with the completed north view at frame 420,
            # while latency above still measures its first valid visible imagery.
            $initialNorth = @($visible | Where-Object { $_.Stage -eq 0 -and $_.Frame -le $capture.Frame -and
                $_.Tiles -gt 0 } | Sort-Object Frame | Select-Object -Last 1)[0]
        }
        if ($i -eq 1) {
            $initialEast = @($visible | Where-Object { $_.Stage -eq 1 -and $_.Frame -le $capture.Frame -and
                $_.Tiles -gt 0 } | Sort-Object Frame | Select-Object -Last 1)[0]
        }
        if ($i -eq 4) {
            $offsetFocusFrame = ($focus | Where-Object { $_.Stage -eq 4 -and $_.Frame -ge $from } | Measure-Object Frame -Minimum).Minimum
            $offsetReuse = @($reuse | Where-Object { $_.Stage -eq 4 -and $_.Frame -ge $offsetFocusFrame -and
                $_.Frame -le $offsetFocusFrame + 1 -and $_.Tiles -ge $initialEast.Tiles -and $_.Level -eq $initialEast.Level -and
                [math]::Abs($_.Longitude-$initialEast.Longitude) -lt .00005 -and
                [math]::Abs($_.Latitude-$initialEast.Latitude) -lt .00005 })
            if (!$offsetReuse) {
                throw "Offset east return lacks reuse of its original east imagery in the first focus frame or its next frame. See $dir"
            }
            $offsetVisible = @($visible | Where-Object { $_.Stage -eq 4 -and $_.Frame -ge $offsetFocusFrame -and
                $_.Frame -le $offsetFocusFrame + 1 -and $_.Tiles -ge $initialEast.Tiles -and $_.Level -eq $initialEast.Level -and
                [math]::Abs($_.Longitude-$initialEast.Longitude) -lt .00005 -and
                [math]::Abs($_.Latitude-$initialEast.Latitude) -lt .00005 })
            if (!$offsetVisible) {
                throw "Offset east return did not promptly display its reused high-resolution imagery. See $dir"
            }
            [pscustomobject]@{ FirstFocusFrame=$offsetFocusFrame; ReuseFrame=$offsetReuse[0].Frame;
                VisibleFrame=$offsetVisible[0].Frame; Level=$offsetVisible[0].Level; Tiles=$offsetVisible[0].Tiles } |
                Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-offset-return.csv"
        }
        $returnFocusFrame = $i -eq 3 ? ($focus | Where-Object { $_.Stage -eq 3 -and $_.Frame -ge $from } | Measure-Object Frame -Minimum).Minimum : 0
        if ($i -eq 3 -and ($first.Frame - $from -gt 12 -or $first.Tiles -lt $initialNorth.Tiles -or
            $first.Level -ne $initialNorth.Level -or [math]::Abs($first.Longitude-$initialNorth.Longitude) -gt .00005 -or
            [math]::Abs($first.Latitude-$initialNorth.Latitude) -gt .00005)) {
            throw "North return did not restore its original imagery coverage within 12 frames (including capture-monitor delay). See $dir"
        }
        if ($i -eq 3 -and @($visible | Where-Object { $_.Stage -eq 3 -and $_.Frame -ge $from -and
            $_.Frame -le $first.Frame -and ($_.Tiles -le 0 -or $_.Level -le 0) }).Count) {
            throw "North return temporarily lost all visible imagery before restoration. See $dir"
        }
        if ($i -eq 3 -and !@($reuse | Where-Object { $_.Stage -eq 3 -and $_.Frame -ge $returnFocusFrame -and
            $_.Frame -le $returnFocusFrame + 1 -and $_.Tiles -ge $initialNorth.Tiles -and $_.Level -eq $initialNorth.Level -and
            [math]::Abs($_.Longitude-$initialNorth.Longitude) -lt .00005 -and
            [math]::Abs($_.Latitude-$initialNorth.Latitude) -lt .00005 }).Count) {
            throw "North return lacks cache reuse in the first actual focus frame or its next frame. See $dir"
        }
        if ($i -eq 3) {
            $reference = Get-VMapRgbPpm "$dir\420.ppm"
            $earlyRows = [Collections.Generic.List[object]]::new()
            foreach ($earlyFrame in 1264,1268,1272) {
                $early = Get-VMapRgbPpm "$dir\$earlyFrame.ppm"
                if ($early.Width -ne $reference.Width -or $early.Height -ne $reference.Height) {
                    throw "Early north-return screenshot dimensions changed. See $dir"
                }
                $difference = [VMapTestWindow]::RgbDifference($reference.Bytes, $reference.Offset,
                    $early.Bytes, $early.Offset, 3*$early.Width*$early.Height)
                $earlyRows.Add([pscustomobject]@{ Frame=$earlyFrame; FirstReturnFocus=$returnFocusFrame;
                    AfterReturn=($earlyFrame -ge $returnFocusFrame); RgbDifference=$difference })
            }
            $earlyRows | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-early-return.csv"
            $afterReturn = @($earlyRows | Where-Object AfterReturn)
            if (!$afterReturn -or @($afterReturn | Where-Object RgbDifference -gt .01).Count) {
                throw "Early north-return imagery differs from the stable frame-420 view (or no early capture followed the return). See $dir"
            }
        }
        $startTime=@($present | Where-Object Frame -ge $from | Select-Object -First 1)
        $endTime=@($present | Where-Object Frame -ge $first.Frame | Select-Object -First 1)
        if (!$startTime -or !$endTime) { throw "Terrain view visibility latency lacks present timestamps. See $dir" }
        $latencies.Add([pscustomobject]@{ Phase=$capture.Label; SwitchBoundaryFrame=$from; FirstVisibleFrame=$first.Frame; FramesToVisible=$first.Frame-$from; MillisecondsToVisible=($endTime[0].TimeUs-$startTime[0].TimeUs)/1000.0; Longitude=$first.Longitude; Latitude=$first.Latitude; Level=$first.Level; Tiles=$first.Tiles })
        $latencies | Export-Csv -NoTypeInformation -LiteralPath "$dir\terrain-view-latency.csv"
    }
    $latencies | Format-Table | Out-String | Write-Output
    Write-Output "Terrain view: five rendered screenshots, fixed-eye cardinal rotations, forward focus and applied visible imagery verified; API dump and CSVs retained"
}

function Test-VMapLiveOrbit([string]$dir, [datetime]$runStart) {
    $pattern = '^LoadMap orbit: utc_ms=(\d+) mjd=([-+0-9.eE]+) begin=([-+0-9.eE]+) end=([-+0-9.eE]+) x=([-+0-9.eE]+) y=([-+0-9.eE]+) z=([-+0-9.eE]+)$'
    $samples = @(
        foreach ($line in Get-Content -LiteralPath "$dir\stderr.txt") {
            if ($line -match $pattern) {
                $values = @(2..7 | ForEach-Object { [double]::Parse($Matches[$_], [Globalization.CultureInfo]::InvariantCulture) })
                if ($values | Where-Object { ![double]::IsFinite($_) }) { throw "Nonfinite live orbit sample. See $dir" }
                [pscustomobject]@{
                    UtcMs = [long]$Matches[1]; Mjd = $values[0]; Begin = $values[1]; End = $values[2]
                    X = $values[3]; Y = $values[4]; Z = $values[5]
                }
            }
        }
    )
    if ($samples.Count -lt 2) { throw "Missing live orbit samples. See $dir" }
    $nowMs = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
    foreach ($sample in $samples) {
        $expectedMjd = 40587.0 + $sample.UtcMs / 86400000.0
        $radius = [math]::Sqrt($sample.X * $sample.X + $sample.Y * $sample.Y + $sample.Z * $sample.Z)
        if ($sample.UtcMs -lt ([DateTimeOffset]$runStart).ToUnixTimeMilliseconds() -or $sample.UtcMs -gt $nowMs -or
            [math]::Abs($sample.Mjd - $expectedMjd) -gt 0.00001 -or $sample.Begin -gt $sample.Mjd -or $sample.End -lt $sample.Mjd -or
            $sample.Begin -ge $sample.End -or $radius -lt 6000000 -or $radius -gt 8000000) {
            throw "Invalid live UTC, orbit window, or WGS84 ECEF position. See $dir"
        }
    }
    $first = $samples[0]
    $last = $samples[-1]
    $seconds = ($last.UtcMs - $first.UtcMs) / 1000.0
    $distance = [math]::Sqrt([math]::Pow($last.X - $first.X, 2) + [math]::Pow($last.Y - $first.Y, 2) + [math]::Pow($last.Z - $first.Z, 2))
    $speed = $distance / $seconds
    if ($seconds -lt 2 -or $speed -lt 1000 -or $speed -gt 12000) {
        throw "Live orbit did not advance plausibly (span ${seconds}s, ECEF speed ${speed}m/s). See $dir"
    }
    Write-Output "Live orbit: $($samples.Count) UTC samples, ${seconds}s span, $([math]::Round($speed, 1)) m/s ECEF speed; current window and position valid ($dir)"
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

function Test-VMapGfsActive([string]$dir) {
    $log = Get-Content -LiteralPath "$dir\stderr.txt" -Raw
    if ($log -notmatch 'GFS weather: (?:cached|online) cycle \d+ valid \d+' -or
        $log -notmatch 'GFS weather: active cycle \d+ valid \d+') {
        throw "GFS forecast was not loaded and activated. See $dir"
    }
}

function Test-VMapGfsProfileActive([string]$dir) {
    $latestGfs = $null
    $profileSources = [Collections.Generic.HashSet[string]]::new()
    $profileCount = 0
    foreach ($line in (Get-Content -LiteralPath "$dir\stderr.txt")) {
        if ($line -match '^GFS weather: active cycle (\d+) valid (\d+)') {
            $latestGfs = "$($Matches[1])/$($Matches[2])"
        } elseif ($line -match '^GFS profile: (?:online|cached) cycle (\d+) valid (\d+)') {
            [void]$profileSources.Add("$($Matches[1])/$($Matches[2])")
        } elseif ($line -match '^GFS profile: active cycle (\d+) valid (\d+)') {
            $pair = "$($Matches[1])/$($Matches[2])"
            if (!$latestGfs -or $pair -ne $latestGfs -or !$profileSources.Contains($pair)) {
                throw "GFS profile activation does not match the latest active GFS cycle. See $dir"
            }
            ++$profileCount
        }
    }
    if (!$profileCount) {
        throw "GFS profile was not activated for the exact active GFS cycle. See $dir"
    }
}

# A hidden Qt window has no Process.MainWindowHandle. Close just the example we started.
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class VMapTestWindow {
    public static double RgbDifference(byte[] first, int firstOffset, byte[] second, int secondOffset, int count) {
        long sum = 0;
        for (int i = 0; i < count; ++i) sum += Math.Abs((int)first[firstOffset+i] - second[secondOffset+i]);
        return (double)sum / count;
    }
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

$startupRuns = @($Example | ForEach-Object { @{ Name = $_; Dir = "$build\startup-$_"; Cache = $null; Case = '' } })
if ($CheckWeatherFallback) {
    $source = $env:VMAP_TEST_CLOUD_CACHE ? $env:VMAP_TEST_CLOUD_CACHE : "$bin\Cache\cloud-weather.bin"
    $original = [IO.File]::ReadAllBytes($source)
    if ($original.Length -ne 3145780) { throw "Unexpected cloud cache length $source" }
    $sourceHashes = @{ $source = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash }
    if ($CheckGfs) {
        $gfsSource = "$source.gfs"
        $gfsOriginal = [IO.File]::ReadAllBytes($gfsSource)
        if ($gfsOriginal.Length -ne 60 + 1440 * 721 * 12) { throw "Unexpected GFS cache length $gfsSource" }
        $sourceHashes[$gfsSource] = (Get-FileHash -LiteralPath $gfsSource -Algorithm SHA256).Hash
    }
    if ($CheckGfsProfile) {
        $profileSource = "$source.gfs.profile"
        $profileOriginal = [IO.File]::ReadAllBytes($profileSource)
        if ($profileOriginal.Length -ne 60 + 1440 * 721 * 29) { throw "Unexpected GFS profile cache length $profileSource" }
        $sourceHashes[$profileSource] = (Get-FileHash -LiteralPath $profileSource -Algorithm SHA256).Hash
    }
    $fallbackRoot = (New-Item -ItemType Directory -Path "$build\weather-fallback-$([guid]::NewGuid().ToString('N'))").FullName
    foreach ($case in 'valid','missing','corrupt','expired') {
        $caseDir = (New-Item -ItemType Directory -Path "$fallbackRoot\$case").FullName
        $cache = "$caseDir\cloud-weather.bin"
        if ($case -ne 'missing') {
            $bytes = [byte[]]$original.Clone()
            if ($case -eq 'corrupt') { $bytes[52] = $bytes[52] -bxor 1 }
            if ($case -eq 'expired') {
                $stamp = [BitConverter]::GetBytes([DateTimeOffset]::UtcNow.AddHours(-24).ToUnixTimeSeconds())
                if ([BitConverter]::IsLittleEndian) { [Array]::Reverse($stamp) }
                [Array]::Copy($stamp,0,$bytes,8,8)
                $content = [byte[]]::new($bytes.Length - 32)
                [Array]::Copy($bytes,0,$content,0,20)
                [Array]::Copy($bytes,52,$content,20,$bytes.Length - 52)
                $digest = [Security.Cryptography.SHA256]::HashData($content)
                [Array]::Copy($digest,0,$bytes,20,32)
            }
            [IO.File]::WriteAllBytes($cache,$bytes)
        }
        $startupRuns += @{ Name = 'LoadQmlMap'; Dir = $caseDir; Cache = $cache; Case = $case; CloudActive = $case -eq 'valid'; GfsActive = $false }
    }
    if ($CheckGfs) {
        foreach ($case in 'gfs-only','gfs-and-gmgsi','gfs-corrupt-gmgsi-valid','gfs-expired-no-gmgsi') {
            $caseDir = (New-Item -ItemType Directory -Path "$fallbackRoot\$case").FullName
            $cache = "$caseDir\cloud-weather.bin"
            $cloudActive = $case -in 'gfs-and-gmgsi','gfs-corrupt-gmgsi-valid'
            if ($cloudActive) { [IO.File]::WriteAllBytes($cache,$original) }
            $bytes = [byte[]]$gfsOriginal.Clone()
            if ($case -eq 'gfs-corrupt-gmgsi-valid') { $bytes[60] = $bytes[60] -bxor 1 }
            if ($case -eq 'gfs-expired-no-gmgsi') {
                # Retain a valid digest while making both cycle and valid UTC stale.
                $expiredCycle = [long]([math]::Floor([DateTimeOffset]::UtcNow.AddDays(-7).ToUnixTimeSeconds() / 21600.0) * 21600)
                foreach ($offset in 8,16) {
                    $stamp = [BitConverter]::GetBytes($expiredCycle)
                    if ([BitConverter]::IsLittleEndian) { [Array]::Reverse($stamp) }
                    [Array]::Copy($stamp,0,$bytes,$offset,8)
                }
                $content = [byte[]]::new($bytes.Length - 32)
                [Array]::Copy($bytes,0,$content,0,28)
                [Array]::Copy($bytes,60,$content,28,$bytes.Length - 60)
                $digest = [Security.Cryptography.SHA256]::HashData($content)
                [Array]::Copy($digest,0,$bytes,28,32)
            }
            [IO.File]::WriteAllBytes("$cache.gfs",$bytes)
            $startupRuns += @{ Name = 'LoadQmlMap'; Dir = $caseDir; Cache = $cache; Case = $case;
                CloudActive = $cloudActive; GfsActive = $case -in 'gfs-only','gfs-and-gmgsi' }
        }
    }
    if ($CheckGfsProfile) {
        foreach ($case in 'profile-valid','profile-wrong-cycle','profile-corrupt','profile-missing') {
            $caseDir = (New-Item -ItemType Directory -Path "$fallbackRoot\$case").FullName
            $cache = "$caseDir\cloud-weather.bin"
            [IO.File]::WriteAllBytes($cache, $original)
            [IO.File]::WriteAllBytes("$cache.gfs", $gfsOriginal)
            if ($case -ne 'profile-missing') {
                $bytes = [byte[]]$profileOriginal.Clone()
                if ($case -eq 'profile-wrong-cycle') {
                    $cycle = [BitConverter]::ToInt64($bytes, 8)
                    if ([BitConverter]::IsLittleEndian) { $cycle = [System.Net.IPAddress]::NetworkToHostOrder($cycle) }
                    $cycleBytes = [BitConverter]::GetBytes([long]($cycle - 21600))
                    if ([BitConverter]::IsLittleEndian) { [Array]::Reverse($cycleBytes) }
                    [Array]::Copy($cycleBytes, 0, $bytes, 8, 8)
                    $content = [byte[]]::new($bytes.Length - 32)
                    [Array]::Copy($bytes, 0, $content, 0, 28)
                    [Array]::Copy($bytes, 60, $content, 28, $bytes.Length - 60)
                    [Array]::Copy([Security.Cryptography.SHA256]::HashData($content), 0, $bytes, 28, 32)
                }
                if ($case -eq 'profile-corrupt') { $bytes[60] = $bytes[60] -bxor 1 }
                [IO.File]::WriteAllBytes("$cache.gfs.profile", $bytes)
            }
            $startupRuns += @{ Name = 'LoadQmlMap'; Dir = $caseDir; Cache = $cache; Case = $case;
                CloudActive = $true; GfsActive = $true; ProfileActive = $case -eq 'profile-valid' }
        }
    }
}
foreach ($run in $startupRuns) {
    $name = $run.Name
    $dir = (New-Item -ItemType Directory -Force -Path $run.Dir).FullName
    $startupFrames = @(0,5,30)
    if ($run.Case) { $startupFrames += 240 }
    elseif ($WeatherFrame) { $startupFrames += $WeatherFrame }
    $environment = @{
        VK_LAYER_PATH = $LayerDir
        VK_INSTANCE_LAYERS = $layers
        VK_SCREENSHOT_FRAMES = $startupFrames -join ','
        VK_SCREENSHOT_DIR = $dir
        VMAP_TEST_FRAME_TIMES = $null
        VMAP_TEST_CAMERA = $null
        VMAP_TEST_SKY = $null
        VMAP_TEST_WEATHER = $null
        VMAP_TEST_GFS = $null
        VMAP_TEST_GFS_PROFILE = $null
    }
    if ($CheckLiveOrbit -and !$run.Case -and $name -eq 'LoadMap') { $environment.VMAP_TEST_LIVE_ORBIT = '1' }
    if ($run.Case) {
        # Online example runs precede the isolated runs and may refresh their
        # normal caches. Snapshot the originals immediately before isolation.
        if ($run.Case -eq 'valid') {
            foreach ($path in @($sourceHashes.Keys)) {
                $sourceHashes[$path] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
            }
        }
        $environment.VMAP_TEST_CLOUD_CACHE = $run.Cache
        $environment.VMAP_TEST_CLOUD_OFFLINE = '1'
    }
    $start = [DateTime]::UtcNow
    $process = Start-Process -FilePath "$bin\$name.exe" -WorkingDirectory $bin -WindowStyle Hidden -PassThru `
        -Environment $environment -RedirectStandardError "$dir\stderr.txt" -RedirectStandardOutput "$dir\stdout.txt"
    try {
        foreach ($frame in $startupFrames) {
            $path = "$dir\$frame.ppm"
            $waitSeconds = $frame -gt 30 ? [math]::Max(15.0, $frame / 20.0 + 10.0) : 15.0
            $deadline = $frame -eq 0 ? $start.AddMilliseconds($MaxFirstFrameMs) : [DateTime]::UtcNow.AddSeconds($waitSeconds)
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
    if (($CheckLiveOrbit -or ($CheckGfs -and $WeatherFrame)) -and !$run.Case) {
        if (!(Select-String -LiteralPath "$dir\stderr.txt" -Pattern '^Cloud weather: active utc \d+$' -Quiet)) {
            throw "$name did not activate an observed cloud frame. See $dir"
        }
        if ($CheckGfs) { Test-VMapGfsActive $dir }
        if ($CheckGfsProfile) { Test-VMapGfsProfileActive $dir }
        if ($CheckLiveOrbit -and $name -eq 'LoadMap') { Test-VMapLiveOrbit $dir $start }
        Write-Output "$name live cloud weather active ($dir)"
    }
    if ($run.Case) {
        $cloudLog = Get-Content -LiteralPath "$dir\stderr.txt" -Raw
        $active = $cloudLog.Contains('Cloud weather: active utc')
        if (!$cloudLog.Contains('Cloud weather: offline mode; network disabled') -or
            $cloudLog -match 'Cloud weather:.*(?:online observation|request succeeded|downloaded|network request|request timeout|fallback failed)') {
            throw "Unexpected offline weather lifecycle for $($run.Case). See $dir"
        }
        if ($run.CloudActive) {
            if (!$cloudLog.Contains('Cloud weather: cached observation UTC') -or !$active) {
                throw "Valid weather cache was not activated. See $dir"
            }
        } elseif ($run.GfsActive) {
            if (!$cloudLog.Contains('Cloud weather: no valid cache; using GFS forecast') -or $active) {
                throw "Invalid GMGSI cache did not retain the valid GFS forecast. See $dir"
            }
        } elseif (!$cloudLog.Contains('Cloud weather: no valid cache; using procedural clouds') -or $active) {
            throw "Invalid weather cache did not retain procedural clouds. See $dir"
        }
        if ($CheckGfs) {
            $gfsActive = $cloudLog -match 'GFS weather: active cycle \d+ valid \d+'
            if (!$cloudLog.Contains('GFS weather: offline mode; network disabled') -or
                $cloudLog -match 'GFS weather:.*(?:online|request|download)') {
                throw "Unexpected offline GFS lifecycle for $($run.Case). See $dir"
            }
            if ($run.GfsActive) {
                Test-VMapGfsActive $dir
            } elseif ($gfsActive -or !$cloudLog.Contains('GFS weather: no valid cache; using remaining cloud sources')) {
                throw "Invalid GFS cache was not rejected. See $dir"
            }
        }
        if ($CheckGfsProfile) {
            $profileActive = $cloudLog -match 'GFS profile: active cycle \d+ valid \d+'
            if ($run.ProfileActive) {
                Test-VMapGfsProfileActive $dir
            } elseif ($profileActive) {
                throw "Invalid GFS profile was not rejected for $($run.Case). See $dir"
            }
        }
        Write-Output "Weather offline fallback $($run.Case) exit 0 ($dir)"
    }
    if ($CheckModels -and $name -eq 'LoadMap') {
        Test-VMapSatellite $dir @('out.osgt','shixian-2.flt')
    }
    Write-Output "$name exit 0"
}

if ($CheckWeatherFallback) {
    foreach ($path in $sourceHashes.Keys) {
        if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $sourceHashes[$path]) {
            throw "Offline fallback runs modified source cache $path"
        }
    }
    Write-Output 'Weather offline fallback source cache SHA-256 unchanged'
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
    if ($SkyFps) { $benchmarks += 'VMapSky' }
    if ($WeatherFps) { $benchmarks += 'VMapWeather' }
    foreach ($name in $benchmarks) {
        $measureFrames = $MeasureFrameTimes -and $name -in 'LoadMap','LoadQmlMap'
        $measureGpu = $MeasureGpuTimes -and $name -in 'LoadMap','LoadQmlMap','VMapProbeDense','VMapProbeOversize'
        $weatherBenchmark = $name -eq 'VMapWeather'
        $skyBenchmark = $name -eq 'VMapSky'
        $sphere = $name -in 'VMapProbeDense','VMapProbeOversize'
        $appName = $weatherBenchmark -or $skyBenchmark -or $sphere -or $name -in 'VMapReflections','VMapProbeMotion' ? 'VMapEarthLighting' : $name
        $dir = (New-Item -ItemType Directory -Force -Path "$build\fps-$name").FullName
        $environment = @{
            VK_LAYER_PATH = $LayerDir; VK_INSTANCE_LAYERS = 'VK_LAYER_LUNARG_monitor'
            VMAP_TEST_FRAME_TIMES = $measureFrames ? '1' : $null
            VMAP_TEST_GPU_TIMES = $measureGpu ? '1' : $null
            VMAP_TEST_CAMERA = $null; VMAP_TEST_SKY = $skyBenchmark ? 'fps' : $null
            VMAP_TEST_WEATHER = $weatherBenchmark ? 'fps' : $null
            VMAP_TEST_GFS = $weatherBenchmark -and $CheckGfs ? '1' : $null
            VMAP_TEST_GFS_PROFILE = $weatherBenchmark -and $CheckGfsProfile ? '1' : $null
            VMAP_TEST_PROFILE_LONGITUDE = $weatherBenchmark -and $CheckGfsProfile ? "$ProfileLongitude" : $null
            VMAP_TEST_PROFILE_LATITUDE = $weatherBenchmark -and $CheckGfsProfile ? "$ProfileLatitude" : $null
            VMAP_TEST_MODEL = $null; VMAP_TEST_MODEL_FPS = $null; VMAP_TEST_INSTANCE_PAGES = $null
            VMAP_TEST_STORAGE_LIMIT = $null; VK_SCREENSHOT_FRAMES = $null; VK_SCREENSHOT_DIR = $null
        }
        if ($measureFrames -and $ColdTileCache) {
            $environment.VMAP_TEST_TIANDITU_DIR = (New-Item -ItemType Directory -Force -Path "$dir\tiles\$([guid]::NewGuid().ToString('N'))").FullName
            Write-Output "$name cold tile cache: $($environment.VMAP_TEST_TIANDITU_DIR)"
        }
        if ($appName -eq 'VMapEarthLighting' -and !$skyBenchmark -and !$weatherBenchmark) {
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
        if ($measureFrames) {
            $presents = @(Get-VMapNativePresents "$dir\stderr.txt")
            $intervals = @(Get-VMapFrameIntervals $presents)
            if (!$intervals.Count) { throw "$name produced no actual per-frame intervals. See $dir" }
            $intervals | Export-Csv -NoTypeInformation -LiteralPath "$dir\frame-times.csv"
            Write-VMapFrameTimeSummary $intervals "$name no-screenshot present-return ($($intervals[0].Thread))"
        }
        if ($measureGpu) {
            $gpuTimes = @(Get-VMapGpuTimes "$dir\stderr.txt" $FpsSamples)
            $gpuTimes | Export-Csv -NoTypeInformation -LiteralPath "$dir\gpu-times.csv"
            Write-VMapGpuTimeSummary $gpuTimes $name
        }

        Test-VMapRenderLog $dir $RequireHdr.IsPresent
        if ($weatherBenchmark -and $CheckGfsProfile) { Test-VMapGfsProfileActive $dir }
        if ($skyBenchmark -and !(Select-String -LiteralPath "$dir\stdout.txt" -SimpleMatch `
            'VMapSky FPS scene: sea-level daylight longitude 91.85 latitude -0.1 distance 20 elevation 0 MJD 61119.25 atmosphere on' -Quiet)) {
            throw "Missing sea-level daylight sky FPS mode. See $dir"
        }
        if ($weatherBenchmark -and (!(Select-String -LiteralPath "$dir\stdout.txt" -SimpleMatch `
            'VMapWeather FPS scene: realtime sunlit sea-level clouds atmosphere on' -Quiet) -or
            !(Select-String -LiteralPath "$dir\stderr.txt" -Pattern 'Cloud weather: active utc \d+' -Quiet))) {
            throw "Missing live observed-cloud sea-level FPS mode. See $dir"
        }
        if ($weatherBenchmark -and $CheckGfs) { Test-VMapGfsActive $dir }
        if ($appName -eq 'VMapEarthLighting' -and !$skyBenchmark -and !$weatherBenchmark) {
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

foreach ($scene in 'earth','model','instances','camera','tianditu','terrainlod','terrainview','sky','weather') {
    $weather = $scene -eq 'weather'
    $sky = $scene -eq 'sky'
    $camera = $scene -eq 'camera'
    $tianditu = $scene -eq 'tianditu'
    $terrainLod = $scene -eq 'terrainlod'
    $terrainView = $scene -eq 'terrainview'
    $terrainTiming = $terrainLod -or $terrainView
    $instancePages = $scene -eq 'instances'
    $models = $scene -in 'model','instances'
    if ($weather ? !$CheckWeather : ($sky ? !$CheckSky : ($terrainView ? !$CheckTerrainView : ($terrainLod ? !$CheckTerrainLod : ($tianditu ? !$CheckTianditu : ($camera ? !$CheckCamera : ($instancePages ? !$CheckInstancePages : ($models ? !$CheckModels : !$CheckLighting)))))))) { continue }
    $lastCapture = $weather ? ($CheckGfsProfile ? 17 : ($CheckGfs ? 12 : 6)) : ($sky ? 20 : ($terrainView ? 4 : ($terrainLod ? 7 : ($tianditu ? 6 : ($camera ? 21 : ($instancePages ? 6 : ($models ? 59 : 24)))))))
    # Each capture advances the test's simulation clock. Never reuse a previous run's frames.
    $dir = (New-Item -ItemType Directory -Path "$build\$scene-lighting-$(Get-Date -Format yyyyMMdd-HHmmssfff)").FullName
    $environment = @{
        VK_LAYER_PATH = $LayerDir
        VK_INSTANCE_LAYERS = $terrainTiming ? ('VK_LAYER_LUNARG_api_dump;' + $layers) : $layers
        # Let the initial TMS imagery arrive before choosing a daylight reference.
        # Subsequent captures change the viewpoint/date in the same running scene.
        VK_SCREENSHOT_FRAMES = $terrainView ? '420,840,1260,1264,1268,1272,1680,2100' : $terrainLod ? '600,1020,1440,1860,2280,2700,3120,3540' : $tianditu ? '600,1020,1440,1860,2280,2700,3120' : ((0..$lastCapture | ForEach-Object {
            $weather ? (480 + 180 * $_ + ($CheckGfs -and $_ -eq 12 ? 180 : 0) + ($CheckGfsProfile -and $_ -ge 13 ? 180 : 0)) : (24 + ($sky ? 16 : $CaptureStep) * $_ + ($camera -and $_ -ge 19 ? 24 : 0) + ($camera -and $_ -eq 21 ? 40 : 0) + ($scene -eq 'earth' -and $_ -ge 18 ? $OceanSettleFrames : 0))
        }) -join ',')
        VK_SCREENSHOT_DIR = $dir
        VMAP_TEST_MODEL = $models ? (Resolve-Path -LiteralPath "$PSScriptRoot\LightingFixture.gltf").Path : $null
        VMAP_TEST_MODEL_FPS = $null
        VMAP_TEST_STORAGE_LIMIT = $null
        VMAP_TEST_INSTANCE_PAGES = $instancePages ? '1' : $null
        VMAP_TEST_FRAME_TIMES = $null
        VMAP_TEST_CAMERA = ($camera -or $tianditu -or $terrainLod -or $terrainView) ? '1' : $null
        VMAP_TEST_TIANDITU_SCENE = $tianditu ? '1' : $null
        VMAP_TEST_TERRAIN_LOD = $terrainLod ? '1' : $null
        VMAP_TEST_TERRAIN_VIEW = $terrainView ? '1' : $null
        VMAP_TEST_TIANDITU_DISABLE = $env:VMAP_TEST_TIANDITU_DISABLE
        VMAP_TEST_TIANDITU_OFFLINE = $env:VMAP_TEST_TIANDITU_OFFLINE
        VMAP_TEST_SKY = $sky ? '1' : $null
        VMAP_TEST_WEATHER = $weather ? '1' : $null
        VMAP_TEST_GFS = $weather -and $CheckGfs ? '1' : $null
        VMAP_TEST_GFS_PROFILE = $weather -and $CheckGfsProfile ? '1' : $null
        VMAP_TEST_PROFILE_LONGITUDE = $weather -and $CheckGfsProfile ? "$ProfileLongitude" : $null
        VMAP_TEST_PROFILE_LATITUDE = $weather -and $CheckGfsProfile ? "$ProfileLatitude" : $null
        VK_APIDUMP_FILE = $terrainTiming ? '1' : $null
        VK_APIDUMP_LOG_FILENAME = $terrainTiming ? "$dir\vulkan-apidump.txt" : $null
        VK_APIDUMP_OUTPUT_RANGE = $terrainTiming ? '0-0' : $null
        VK_APIDUMP_TIMESTAMP = $terrainTiming ? 'TRUE' : $null
        VK_APIDUMP_DETAILED = $terrainTiming ? 'FALSE' : $null
        VK_APIDUMP_FLUSH = $terrainTiming ? 'FALSE' : $null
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
    if ($terrainView) { Test-VMapTerrainView $dir }
    if ($process.ExitCode -ne 0) { throw "Lighting test exited with $($process.ExitCode). See $dir" }
    Test-VMapRenderLog $dir $true
    if ($weather) {
        if (!(Select-String -LiteralPath "$dir\stderr.txt" -Pattern 'Cloud weather: active utc \d+' -Quiet)) {
            throw "Observed cloud blend never became active. See $dir"
        }
        if ($CheckGfs) { Test-VMapGfsActive $dir }
        if ($CheckGfsProfile) { Test-VMapGfsProfileActive $dir }
        Write-Output "VMapEarthLighting observed weather checks exit 0 ($dir)"
        continue
    }
    if ($sky) {
        Write-Output "VMapEarthLighting sky checks exit 0 ($dir)"
        continue
    }
    if ($camera) {
        Test-VMapCamera $dir
        Write-Output "VMapEarthLighting camera checks exit 0 ($dir)"
        continue
    }
    if ($terrainView) {
        Write-Output "VMapEarthLighting terrain view sequence exit 0 ($dir)"
        continue
    }
    if ($terrainLod) {
        Test-VMapTerrainLod $dir
        Write-Output "VMapEarthLighting terrain LOD sequence exit 0 ($dir)"
        continue
    }
    if ($tianditu) {
        Test-VMapTianditu $dir
        Write-Output "VMapEarthLighting Tianditu checks exit 0 ($dir)"
        continue
    }
    if ($models) {
        $log = Get-Content -LiteralPath "$dir\stderr.txt"
        $storage = @(Get-VMapStorageUsage $log $dir $limit)
        $peak = [pscustomobject]@{
            Geometry = ($storage | Measure-Object Geometry -Maximum).Maximum
            Instances = ($storage | Measure-Object Instances -Maximum).Maximum
        }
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
    if (!$models -and (Test-Path -LiteralPath "$bin\Data\Earth\dem.tif")) {
        $terrainApplications = @(Get-VMapTerrainApplications (Get-Content -LiteralPath "$dir\stderr.txt" -Raw))
        if (!($terrainApplications | Where-Object Vertices -gt 0)) {
            throw "Near terrain did not apply a nonempty mesh. See $dir\stderr.txt"
        }
    }
    Write-Output "VMapEarthLighting exit 0 ($dir)"
}
