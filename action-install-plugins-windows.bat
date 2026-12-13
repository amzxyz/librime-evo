@echo off
setlocal EnableExtensions EnableDelayedExpansion

if not defined RIME_ROOT set "RIME_ROOT=%CD%"

rem for GitHub pull request #1, git checkout 1/merge
set "clone_options=--config remote.origin.fetch=+refs/pull/*:refs/remotes/origin/* --depth 1 --no-single-branch"

echo RIME_PLUGINS=%RIME_PLUGINS% > version-info.txt
echo librime >> version-info.txt
git describe --always >> version-info.txt

if defined RIME_PLUGINS (
  for %%s in (%RIME_PLUGINS%) do call :install_plugin "%%~s" || exit /b 1
)
exit /b 0

:install_plugin
set "plugin=%~1"
echo plugin: !plugin!
set "slug="
set "branch="
for /f "tokens=1,* delims=@" %%a in ("!plugin!") do (
  set "slug=%%a"
  set "branch=%%b"
)

for /f "tokens=1,2,* delims=/" %%a in ("!slug!") do (
  if not "%%c"=="" (
    set "owner=%%a"
    set "repository=%%b"
    set "subdir=%%c"
    goto :collection_package
  )
)

set "plugin_project=!slug!"
for %%I in ("!plugin_project!") do set "plugin_project=%%~nxI"
set "plugin_project=!plugin_project:librime-=!"
set "plugin_dir=plugins\!plugin_project!"
if not exist "!plugin_dir!\CMakeLists.txt" (
  git clone !clone_options! "https://github.com/!slug!.git" "!plugin_dir!"
  if errorlevel 1 exit /b 1
  if defined branch (
    git -C "!plugin_dir!" checkout "!branch!"
    if errorlevel 1 exit /b 1
  )
  git -C "!plugin_dir!" submodule update --init --recursive
  if errorlevel 1 exit /b 1
)
goto :action_install_plugin

:collection_package
if "!subdir:~0,1!"=="/" exit /b 1
if "!subdir:..=!" NEQ "!subdir!" exit /b 1
set "subdir_win=!subdir:/=\!"
for %%I in ("!subdir_win!") do set "plugin_project=%%~nxI"
set "plugin_dir=plugins\!plugin_project!"
set "marker=!plugin_dir!\.rime-plugin-source"

if exist "!plugin_dir!" (
  if exist "!marker!" (
    findstr /x /c:"repository=!owner!/!repository!" "!marker!" >nul
    if errorlevel 1 exit /b 1
    findstr /x /c:"path=!subdir!" "!marker!" >nul
    if errorlevel 1 exit /b 1
    rmdir /s /q "!plugin_dir!"
  ) else (
    if exist "!plugin_dir!\CMakeLists.txt" (
      echo Using local plugin source: !plugin_dir!
      goto :action_install_plugin
    )
    echo Refusing to overwrite existing directory: !plugin_dir!
    exit /b 1
  )
)

set "source_dir=%TEMP%\rime-plugin-!RANDOM!-!RANDOM!"
echo Fetching !owner!/!repository!:!subdir!@!branch!
git clone --filter=blob:none --depth 1 --sparse "https://github.com/!owner!/!repository!.git" "!source_dir!"
if errorlevel 1 exit /b 1
if defined branch (
  git -C "!source_dir!" fetch --depth 1 origin "!branch!"
  if errorlevel 1 (
    rmdir /s /q "!source_dir!"
    exit /b 1
  )
  git -C "!source_dir!" checkout --detach FETCH_HEAD
  if errorlevel 1 (
    rmdir /s /q "!source_dir!"
    exit /b 1
  )
)
git -C "!source_dir!" sparse-checkout set --cone "!subdir!"
if errorlevel 1 (
  rmdir /s /q "!source_dir!"
  exit /b 1
)
if not exist "!source_dir!\!subdir_win!\CMakeLists.txt" (
  echo Missing CMakeLists.txt in !owner!/!repository!/!subdir!
  rmdir /s /q "!source_dir!"
  exit /b 1
)
mkdir "!plugin_dir!" 2>nul
xcopy "!source_dir!\!subdir_win!\*" "!plugin_dir!\" /E /I /H /Y >nul
if errorlevel 1 (
  rmdir /s /q "!source_dir!"
  exit /b 1
)
for /f %%r in ('git -C "!source_dir!" rev-parse HEAD') do set "plugin_revision=%%r"
(
  echo repository=!owner!/!repository!
  echo path=!subdir!
  echo revision=!plugin_revision!
) > "!marker!"
rmdir /s /q "!source_dir!"

:action_install_plugin
set "plugin_revision="
if exist "!plugin_dir!\.rime-plugin-source" (
  for /f "tokens=1,* delims==" %%a in (!plugin_dir!\.rime-plugin-source) do (
    if "%%a"=="revision" set "plugin_revision=%%b"
  )
)
if not defined plugin_revision (
  for /f %%r in ('git -C "!plugin_dir!" describe --always 2^>nul') do set "plugin_revision=%%r"
)
if not defined plugin_revision set "plugin_revision=local"
echo !plugin! !plugin_revision!>>version-info.txt
if exist "!plugin_dir!\action-install.bat" (
  pushd "!plugin_dir!"
  call action-install.bat
  if errorlevel 1 (
    popd
    exit /b 1
  )
  popd
)
exit /b 0
