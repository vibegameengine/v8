@echo on
set PATH=C:\Projects\depot_tools;%PATH%
set DEPOT_TOOLS_WIN_TOOLCHAIN=0
set DEPOT_TOOLS_UPDATE=0
set GYP_MSVS_VERSION=2022
set DIST=C:\Projects\v8-build\dist
cd /d C:\Projects\v8-build\v8 || exit /b 3
python vge\patch_build_config.py || exit /b 4
if not exist out.gn\vge mkdir out.gn\vge
copy /y vge\args.gn out.gn\vge\args.gn || exit /b 5
call gn gen out.gn\vge || exit /b 10
call ninja -k 0 -C out.gn\vge v8_monolith || exit /b 11
copy /y out.gn\vge\obj\v8_monolith.lib %DIST%\Lib\Win64MD\wee8.lib || exit /b 12
copy /y out.gn\vge\icudtl.dat %DIST%\Data\icudtl.dat || exit /b 13
xcopy /y /e /i include %DIST%\Inc || exit /b 14
copy /y out.gn\vge\gen\include\v8-gn.h %DIST%\Inc\v8-gn.h || exit /b 15
exit /b 0
