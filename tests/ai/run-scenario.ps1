# T-037: PowerShell twin of tests/ai/run-scenario.sh for Windows (PowerShell 5.1 or 7+).
#
#   powershell -ExecutionPolicy Bypass -File tests\ai\run-scenario.ps1 m1-loop
#   pwsh -File tests/ai/run-scenario.ps1 m1-loop [-EngineBin <path>] [-Model <model>] [-Out <dir>]
#
# Starts a headless engine on a free port, prepares the scenario's starting project (tests/ai/setup.mjs), writes an MCP config with only the vibe-daw MCP server, runs
# `claude -p` with the "## Prompt" section of tests/ai/<name>.md, isolated from this repository (working
# directory in a fresh temp folder outside the repo, --setting-sources user, --tools= so there are no built-in
# tools, only the vibe-daw MCP tools), saves the transcript, runs the checker and stops the engine.
# Output folder: -Out / $env:VIBE_AI_OUT, default a new folder vibe-ai-<name>-<timestamp>-<random> in %TEMP%.
# Exit code: 0 = checker passed, 1 = checker failed, 2 = setup or Claude failure.
[CmdletBinding()]
param(
  [Parameter(Mandatory = $true, Position = 0)][string]$Name,
  [string]$EngineBin = $env:VIBE_ENGINE_BIN,
  [string]$Model = $env:CLAUDE_MODEL,
  [string]$Out = $env:VIBE_AI_OUT,
  [string]$ClaudeBin = $(if ($env:CLAUDE_BIN) { $env:CLAUDE_BIN } else { "claude" })
)
$ErrorActionPreference = "Stop"
# UTF-8 for text piped to and read from native programs (PowerShell 5.1 defaults to ASCII/OEM code pages,
# which would turn the prompt's "–" into "?").
$utf8 = New-Object System.Text.UTF8Encoding $false
$OutputEncoding = $utf8
[Console]::OutputEncoding = $utf8

# Setup failures exit 2 ("Write-Error" would be terminating under "Stop" and exit 1 = "checker failed").
function Exit-Setup([string]$Message) {
  Write-Host "[run-scenario] $Message" -ForegroundColor Red
  exit 2
}

$here = $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $here "..\..")).Path
if (-not (Test-Path (Join-Path $here "$Name.md"))) { Exit-Setup "no scenario file $here\$Name.md" }
if (-not (Get-Command node -ErrorAction SilentlyContinue)) { Exit-Setup "node (22.12+) is required" }
if (-not (Get-Command $ClaudeBin -ErrorAction SilentlyContinue)) {
  Exit-Setup "Claude Code CLI '$ClaudeBin' not found (npm i -g @anthropic-ai/claude-code)"
}

if (-not $EngineBin) {
  $candidates = @(
    "build\windows-debug\bin\Debug\vibe-engine.exe", "build\windows-release\bin\Release\vibe-engine.exe",
    "build\windows-ninja-debug\bin\vibe-engine.exe", "build\windows-debug\bin\vibe-engine.exe"
  )
  foreach ($candidate in $candidates) {
    $path = Join-Path $repoRoot $candidate
    if (Test-Path $path) { $EngineBin = $path; break }
  }
}
if (-not $EngineBin -or -not (Test-Path $EngineBin)) {
  Exit-Setup "vibe-engine.exe not found under $repoRoot\build; build it (cmake --preset windows-debug; cmake --build --preset windows-debug) or pass -EngineBin"
}

$tempRoot = [System.IO.Path]::GetTempPath()
$stamp = "{0}-{1}" -f (Get-Date -Format "yyyyMMdd-HHmmss"), ([System.IO.Path]::GetRandomFileName() -replace '\.', '')
if (-not $Out) { $Out = Join-Path $tempRoot ("vibe-ai-{0}-{1}" -f $Name, $stamp) }
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$Out = (Resolve-Path $Out).Path
Write-Host "[run-scenario] output: $Out"

# The agent's working directory: always a fresh folder outside the repository (also when -Out points into it),
# because Claude Code loads CLAUDE.md from the working directory and every parent directory.
$agentCwd = Join-Path $tempRoot ("vibe-ai-cwd-{0}" -f $stamp)
New-Item -ItemType Directory -Force -Path $agentCwd | Out-Null
$agentCwd = (Resolve-Path $agentCwd).Path
if (($agentCwd.TrimEnd('\') + '\').StartsWith($repoRoot.TrimEnd('\') + '\', [System.StringComparison]::OrdinalIgnoreCase)) {
  Remove-Item -Recurse -Force $agentCwd
  Exit-Setup "the agent's working directory $agentCwd is inside the repository; set TEMP outside it"
}

# Always (re)build the MCP server bundle (< 1 s), so a stale dist\ from an older checkout is never used.
$serverEntry = Join-Path $repoRoot "mcp-server\dist\main.js"
Write-Host "[run-scenario] building the MCP server"
Push-Location (Join-Path $repoRoot "mcp-server")
try { & node build.mjs; $buildStatus = $LASTEXITCODE }
finally { Pop-Location }
if ($buildStatus -ne 0) {
  Remove-Item -Recurse -Force $agentCwd
  Exit-Setup "MCP server build failed (run pnpm install)"
}

# Engine with isolated settings (ADR-019): its own APPDATA/HOME inside the output folder.
$engineHome = Join-Path $Out "engine\home"
New-Item -ItemType Directory -Force -Path $engineHome | Out-Null
$engineLog = Join-Path $Out "engine\engine.log"
$engineErr = Join-Path $Out "engine\engine.stderr.log"
$savedEnv = @{ APPDATA = $env:APPDATA; HOME = $env:HOME; USERPROFILE = $env:USERPROFILE }
$env:APPDATA = Join-Path $engineHome "AppData"; $env:HOME = $engineHome; $env:USERPROFILE = $engineHome
try {
  $engine = Start-Process -FilePath $EngineBin -ArgumentList "--headless", "--port", "0" -PassThru -NoNewWindow `
    -RedirectStandardOutput $engineLog -RedirectStandardError $engineErr
}
catch {
  Remove-Item -Recurse -Force $agentCwd -ErrorAction SilentlyContinue
  Exit-Setup "cannot start $EngineBin`: $_"
}
finally {
  $env:APPDATA = $savedEnv.APPDATA; $env:HOME = $savedEnv.HOME; $env:USERPROFILE = $savedEnv.USERPROFILE
}

# Inside this try, Write-Error is terminating under "Stop" and lands in the catch below (exit 2).
$exitCode = 2
try {
  $port = $null
  $deadline = (Get-Date).AddSeconds(60)
  while (-not $port) {
    if ($engine.HasExited) { Write-Error ("engine exited before listening:`n" + (Get-Content $engineLog -Raw)) }
    if ((Get-Date) -gt $deadline) { Write-Error "engine did not print VIBE_RPC_PORT within 60 s" }
    Start-Sleep -Milliseconds 100
    $line = Get-Content $engineLog -ErrorAction SilentlyContinue | Where-Object { $_ -match '^VIBE_RPC_PORT=(\d+)' } | Select-Object -First 1
    if ($line -and $line -match '^VIBE_RPC_PORT=(\d+)') { $port = $Matches[1] }
  }
  $url = "ws://127.0.0.1:$port"
  Write-Host "[run-scenario] engine: $url (pid $($engine.Id))"

  # T-058: the scenario's prepared project, if it has one (no-op for scenarios that start from an empty project).
  $ErrorActionPreference = "Continue"
  & node (Join-Path $here "setup.mjs") $Name --engine-url $url --dir (Join-Path $Out "setup") |
    Tee-Object -FilePath (Join-Path $Out "setup.txt")
  $setupStatus = $LASTEXITCODE
  $ErrorActionPreference = "Stop"
  if ($setupStatus -ne 0) { Write-Error "scenario setup failed (exit $setupStatus)" }

  $mcpConfig = Join-Path $Out "mcp-config.json"
  $config = @{ mcpServers = @{ "vibe-daw" = @{ command = "node"; args = @($serverEntry); env = @{ VIBE_ENGINE_URL = $url } } } }
  # UTF-8 without BOM (Claude Code parses the file as JSON).
  [System.IO.File]::WriteAllText($mcpConfig, ($config | ConvertTo-Json -Depth 6))

  $promptFile = Join-Path $Out "prompt.txt"
  # T-088: --setup-dir fills in {{setupDir}} of prompts that refer to files of the prepared project (m4-versions).
  & node (Join-Path $here "prompt.mjs") $Name --setup-dir (Join-Path $Out "setup") | Out-File -FilePath $promptFile -Encoding utf8
  if ($LASTEXITCODE -ne 0) { Write-Error "cannot read the prompt" }

  # --setting-sources user: no project/local settings (hooks, permissions); "--tools=" (one argument, because
  # PowerShell 5.1 drops an empty "" argument): no built-in tools, only the MCP tools of --mcp-config.
  $claudeArgs = @("-p", "--mcp-config", $mcpConfig, "--strict-mcp-config", "--setting-sources", "user", "--tools=",
    "--allowedTools", "mcp__vibe-daw", "--output-format", "stream-json", "--verbose")
  if ($Model) { $claudeArgs += @("--model", $Model) }

  $transcript = Join-Path $Out "transcript.jsonl"
  Write-Host "[run-scenario] running Claude Code (transcript: $transcript)"
  Push-Location $agentCwd
  # PowerShell 5.1 turns native stderr lines into terminating errors under "Stop".
  $ErrorActionPreference = "Continue"
  try {
    Get-Content $promptFile -Raw | & $ClaudeBin @claudeArgs 2> (Join-Path $Out "claude.stderr") | Out-File -FilePath $transcript -Encoding utf8
    $claudeStatus = $LASTEXITCODE
  }
  finally { Pop-Location; $ErrorActionPreference = "Stop" }
  Write-Host "[run-scenario] claude exit code: $claudeStatus"
  # No output at all (not signed in, crash): skip the answer, still run the checker (like the bash script).
  $lines = @(Get-Content $transcript -ErrorAction SilentlyContinue | Where-Object { $_ })
  [array]::Reverse($lines)
  foreach ($line in $lines) {
    try { $evt = $line | ConvertFrom-Json } catch { continue }
    if ($evt.type -eq "result") { $evt.result | Tee-Object -FilePath (Join-Path $Out "answer.txt"); break }
  }

  Write-Host "[run-scenario] checking"
  $ErrorActionPreference = "Continue"
  # T-068: the checker also gets the transcript (the agent's tool calls) and the setup's baseline, if any.
  $checkArgs = @("--engine-url", $url, "--save", (Join-Path $Out "state.json"), "--transcript", $transcript)
  foreach ($baseline in @(Get-ChildItem -Path (Join-Path $Out "setup") -Filter "*-baseline.json" -File -ErrorAction SilentlyContinue)) {
    $checkArgs += @("--baseline", $baseline.FullName)
  }
  & node (Join-Path $here "check.mjs") $Name @checkArgs |
    Tee-Object -FilePath (Join-Path $Out "check.txt")
  $checkStatus = $LASTEXITCODE
  $ErrorActionPreference = "Stop"
  $exitCode = $checkStatus
  if ($claudeStatus -ne 0) {
    Write-Warning "Claude Code failed (exit $claudeStatus); see $Out\claude.stderr"
    if ($checkStatus -ne 0) { $exitCode = 2 }
  }
}
catch {
  Write-Host "[run-scenario] $_" -ForegroundColor Red
  $exitCode = 2
}
finally {
  if (-not $engine.HasExited) {
    Stop-Process -Id $engine.Id -ErrorAction SilentlyContinue
    $engine.WaitForExit(15000) | Out-Null
  }
  Remove-Item -Recurse -Force $agentCwd -ErrorAction SilentlyContinue
}
Write-Host "[run-scenario] results: $Out"
exit $exitCode
