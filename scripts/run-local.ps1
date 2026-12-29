$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
cmake -S $Root -B "$Root/build" -A x64
cmake --build "$Root/build" --config Release
ctest --test-dir "$Root/build" -C Release --output-on-failure
& "$Root/build/Release/crisp_server.exe"
