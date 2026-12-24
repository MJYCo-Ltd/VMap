@echo off
call "D:\MyInstall\VS2026\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
set VULKAN_SDK=D:\MyInstall\VulkanSDK\1.3.216.0
set "PATH=D:\MyInstall\VS2026\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;D:\MyInstall\VS2026\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;D:\MyInstall\Qt\6.11.1\msvc2022_64\bin;%PATH%"
if not exist "E:\Code\Git\MJY\VMap\build-rel" mkdir "E:\Code\Git\MJY\VMap\build-rel"
cmake -S "E:\Code\Git\MJY\VMap" -B "E:\Code\Git\MJY\VMap\build-rel" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=E:/Code/Git/OpenSouce/vcpkg/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows -DCMAKE_PREFIX_PATH=D:/MyInstall/Qt/6.11.1/msvc2022_64;E:/Code/Git/OpenSouce/vcpkg/installed/x64-windows;E:/Code/Git/OpenSouce/vsgCs/install -DVMAP_VSGCS_ROOT=E:/Code/Git/OpenSouce/vsgCs/install
if errorlevel 1 exit /b 1
cmake --build "E:\Code\Git\MJY\VMap\build-rel" --config Release
exit /b %ERRORLEVEL%
