<#
************************************************************************************************
* Function    : DebugChannelEnumeration.ps1
* Description : Build debug symbols, launch a fresh x86 Windows PowerShell host if required and
*               wait for a mixed-mode debugger before running Enumerate.
* Parameters  : None
* Return      : Channel records from the Enumerate command.
* Exceptions  : Missing tools, failed builds or scan errors prevent completion.
* Notes       : Select the managed .NET Framework and Native debugger engines in Visual Studio.
************************************************************************************************
#>
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
if ($env:OS -ne 'Windows_NT') { throw 'Windows is required.' }
# Check process bitness and PowerShell edition. On 64-bit Windows, SysWOW64 contains the 32-bit host.
if ([IntPtr]::Size -ne 4 -or $PSVersionTable.PSEdition -ne 'Desktop') {
    $x86PowerShell = if ([Environment]::Is64BitOperatingSystem) {
        Join-Path $env:WINDIR 'SysWOW64\WindowsPowerShell\v1.0\powershell.exe'
    } else {
        Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    }
    & $x86PowerShell -NoProfile -NoLogo -File $PSCommandPath
    if ($LASTEXITCODE -ne 0) { throw 'x86 debugger host failed.' }
    return
}
# A previously loaded DiagnosticHost may have stale symbols. Require a new process before compiling.
if ('DiagnosticHost' -as [type]) { throw 'Restart in a new PowerShell process so an older DiagnosticHost cannot be reused.' }
$applicationRoot = Split-Path -Parent $PSScriptRoot
$projectRoot = Split-Path -Parent $applicationRoot
$hostSource = Join-Path $applicationRoot 'DiagnosticHost.cs'
$entryScript = Join-Path $applicationRoot 'UdsClient.ps1'
$compilerPath = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
foreach ($path in @($hostSource, $entryScript, $compilerPath)) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing file $path" }
}
# Switch to the project root so CMake can locate its presets. Restore the original location in finally.
Push-Location -LiteralPath $projectRoot
try {
    & cmake --preset x86-tests
    if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed.' }
    # Build the three DL backends queried by Enumerate. UDS and TP are not required for discovery.
    & cmake --build --preset x86-tests-debug --target DL_Peak DL_Vector DL_ControlCAN
    if ($LASTEXITCODE -ne 0) { throw 'Native Debug build failed.' }
    # Isolate generated files by PID so concurrent debug sessions do not lock the same assembly.
    $symbolDirectory = Join-Path $projectRoot "build\x86-tests\DiagnosticHostDebug\$PID"
    $null = New-Item -ItemType Directory -Path $symbolDirectory -Force
    $assemblyPath = Join-Path $symbolDirectory 'DiagnosticHost.dll'
    $symbolPath = Join-Path $symbolDirectory 'DiagnosticHost.pdb'
    # Compile for x86 with full symbols and optimizations disabled. The PDB must match this source version.
    & $compilerPath /nologo /target:library /platform:x86 /debug:full /optimize- "/out:$assemblyPath" "/pdb:$symbolPath" $hostSource
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $symbolPath)) { throw 'C# debug build failed.' }
    # Attach VS2022 to this PID with managed .NET Framework and native debugging. Break after each scan in CanBackend.ReadChannelSnapshot.
    Write-Host "Attach VS2022 to powershell.exe PID $PID (x86)" -ForegroundColor Cyan
    Write-Host 'Select Managed (.NET Framework 4.x) and Native. Set breakpoints before continuing.'
    Write-Host "Symbols  $symbolPath"
    $null = Read-Host 'After attaching the debugger, press Enter here to run Enumerate'
    # Load the assembly with its symbols. The main script reuses this type and skips dynamic compilation.
    Add-Type -Path $assemblyPath
    if (!('DiagnosticHost' -as [type])) { throw 'Debug assembly did not load.' }
    & $entryScript -Mode Enumerate -Configuration Debug
} finally {
    Pop-Location
}
