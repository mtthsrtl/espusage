param(
    [string]$DeviceUrl = "http://192.168.178.123",
    [ValidateSet("All", "Codex", "Cursor", "Claude")]
    [string]$Provider = "All",
    [string]$ApiKey,
    [switch]$NoRefresh,
    [switch]$DiagnosticsOnly,
    [switch]$ForceClaudeLogin
)

# One-shot sync: reads local Codex/Cursor/Claude credentials and pushes them to ESP Usage.
# Usage:
#   powershell -File tools\sync-tokens.ps1
#   powershell -File tools\sync-tokens.ps1 -Provider Codex
#   powershell -File tools\sync-tokens.ps1 -DiagnosticsOnly
#
# API key resolution order:
#   1) -ApiKey
#   2) $env:ESPUSAGE_TOKEN_API_KEY
#   3) tools\.token-api-key (gitignored)
#   4) interactive prompt (saved to tools\.token-api-key)

$ErrorActionPreference = "Stop"
$DeviceUrl = $DeviceUrl.TrimEnd("/")
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$KeyFile = Join-Path $ScriptDir ".token-api-key"
$ClaudeClientId = "9d1c250a-e61b-44d9-88ed-5944d1962f5e"
$ClaudeTokenUrl = "https://platform.claude.com/v1/oauth/token"
# Public ChatGPT/Codex CLI OAuth client used by ~/.codex/auth.json refresh tokens.
$CodexClientId = "app_EMoamEEZ73f0CkXaXp7hrann"
$CodexTokenUrl = "https://auth.openai.com/oauth/token"

function Write-Step([string]$msg) { Write-Host "[sync] $msg" }

function Get-ApiKey {
    param([string]$Provided)
    if (-not [string]::IsNullOrWhiteSpace($Provided)) { return $Provided.Trim() }
    if (-not [string]::IsNullOrWhiteSpace($env:ESPUSAGE_TOKEN_API_KEY)) { return $env:ESPUSAGE_TOKEN_API_KEY.Trim() }
    if (Test-Path -LiteralPath $KeyFile) {
        $fromFile = (Get-Content -LiteralPath $KeyFile -Raw).Trim()
        if ($fromFile.Length -ge 12) { return $fromFile }
    }
    # Firmware accepts token pushes from private LAN without a key.
    return ""
}

function Get-Diagnostics {
    try {
        return Invoke-RestMethod -Uri "$DeviceUrl/api/diagnostics" -TimeoutSec 20
    } catch {
        throw "Cannot reach diagnostics at $DeviceUrl/api/diagnostics : $($_.Exception.Message)"
    }
}

function Show-Diagnostics($diag) {
    Write-Host ""
    Write-Host "=== ESP Usage diagnostics ($($diag.version)) ==="
    Write-Host ("uptime={0}m heap={1} rssi={2} reset={3}" -f [math]::Round($diag.uptime_ms/60000), $diag.free_heap, $diag.rssi, $diag.reset_reason)
    foreach ($name in @("cursor", "codex", "claude")) {
        $p = $diag.$name
        if (-not $p) { continue }
        $extra = ""
        if ($name -eq "claude" -and $p.cooldown_ms -gt 0) {
            $extra = " cooldown=$([math]::Ceiling($p.cooldown_ms/60000))m"
        }
        Write-Host ("{0,-7} ok={1,-5} age={2,4}s  {3}{4}" -f $name, $p.ok, [math]::Round(($p.age_ms|ForEach-Object{$_})/1000), $p.status, $extra)
    }
    if ($diag.http) {
        Write-Host "--- last HTTP ---"
        foreach ($h in $diag.http) {
            Write-Host ("  {0,-7} code={1} age={2}s detail={3}" -f $h.provider, $h.last_code, [math]::Round($h.age_ms/1000), $h.detail)
        }
    }
    Write-Host ("advice: {0}" -f $diag.advice)
    Write-Host ""
}

function Refresh-CodexToken([string]$authPath) {
    $auth = Get-Content -LiteralPath $authPath -Raw | ConvertFrom-Json
    $refresh = [string]$auth.tokens.refresh_token
    if ([string]::IsNullOrWhiteSpace($refresh)) { return $auth }
    Write-Step "Refreshing Codex access token..."
    try {
        $tok = Invoke-RestMethod -Method Post -Uri $CodexTokenUrl -ContentType "application/x-www-form-urlencoded" -Body @{
            grant_type    = "refresh_token"
            refresh_token = $refresh
            client_id     = $CodexClientId
            scope         = "openid profile email offline_access"
        }
        if ($tok.access_token) {
            $auth.tokens.access_token = [string]$tok.access_token
            if ($tok.refresh_token) { $auth.tokens.refresh_token = [string]$tok.refresh_token }
            if ($tok.id_token) { $auth.tokens.id_token = [string]$tok.id_token }
            $auth.last_refresh = (Get-Date).ToString("o")
            ($auth | ConvertTo-Json -Depth 8) | Set-Content -LiteralPath $authPath -Encoding UTF8
            Write-Step "Codex refresh OK."
        }
    } catch {
        Write-Step "Codex refresh failed ($($_.Exception.Message)) — using existing access_token."
    }
    return $auth
}

function Get-CursorToken {
    $reader = Join-Path $ScriptDir "read-cursor-token.py"
    if (-not (Test-Path -LiteralPath $reader)) { throw "Missing $reader" }
    $out = & python $reader 2>&1
    $token = ($out | Out-String).Trim()
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($token) -or $token -match '(?i)traceback|syntaxerror|missing|required') {
        throw "Could not decrypt Cursor token. Install: python -m pip install pywin32 pycryptodome==3.21.0. Details: $token"
    }
    if ($token.StartsWith("cursor-safe-storage:")) {
        throw "Cursor token still encrypted after decrypt helper."
    }
    return $token
}

function Refresh-ClaudeToken([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $null }
    $cred = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
    if (-not $cred.claudeAiOauth -or -not $cred.claudeAiOauth.refreshToken) { return $null }
    $nowMs = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
    $expiresAt = [int64]$cred.claudeAiOauth.expiresAt
    $access = [string]$cred.claudeAiOauth.accessToken
    if ($access -and $expiresAt -gt ($nowMs + 120000) -and -not $ForceClaudeLogin -and -not $NoRefresh) {
        Write-Step "Claude access token still valid."
        return @{ Token = $access; Org = [string]$cred.organizationUuid }
    }
    if ($NoRefresh -and $access) {
        return @{ Token = $access; Org = [string]$cred.organizationUuid }
    }
    Write-Step "Refreshing Claude OAuth token..."
    try {
        $tok = Invoke-RestMethod -Method Post -Uri $ClaudeTokenUrl -ContentType "application/x-www-form-urlencoded" -Body @{
            grant_type    = "refresh_token"
            refresh_token = [string]$cred.claudeAiOauth.refreshToken
            client_id     = $ClaudeClientId
        } -Headers @{ Accept = "application/json, text/plain, */*"; "User-Agent" = "claude-code/2.0.0" }
        $cred.claudeAiOauth.accessToken = [string]$tok.access_token
        if ($tok.refresh_token) { $cred.claudeAiOauth.refreshToken = [string]$tok.refresh_token }
        $cred.claudeAiOauth.expiresAt = [int64]($nowMs + ([int]$tok.expires_in * 1000))
        ($cred | ConvertTo-Json -Depth 8) | Set-Content -LiteralPath $path -Encoding UTF8
        Write-Step "Claude refresh OK."
        return @{ Token = [string]$tok.access_token; Org = [string]$cred.organizationUuid }
    } catch {
        Write-Step "Claude refresh failed: $($_.Exception.Message)"
        Write-Step "Run: powershell -File tools\claude-google-login.ps1"
        if ($access) { return @{ Token = $access; Org = [string]$cred.organizationUuid } }
        return $null
    }
}

if ($DiagnosticsOnly) {
    Show-Diagnostics (Get-Diagnostics)
    exit 0
}

$ApiKey = Get-ApiKey -Provided $ApiKey
$body = @{}
if (-not [string]::IsNullOrWhiteSpace($ApiKey)) { $body.api_key = $ApiKey }
$wantCodex = $Provider -in @("All", "Codex")
$wantCursor = $Provider -in @("All", "Cursor")
$wantClaude = $Provider -in @("All", "Claude")

if ($wantCodex) {
    $codexAuthPath = Join-Path $env:USERPROFILE ".codex\auth.json"
    if (-not (Test-Path -LiteralPath $codexAuthPath)) { throw "Codex auth missing: $codexAuthPath" }
    $codexAuth = if ($NoRefresh) {
        Get-Content -LiteralPath $codexAuthPath -Raw | ConvertFrom-Json
    } else {
        Refresh-CodexToken $codexAuthPath
    }
    $codexToken = [string]$codexAuth.tokens.access_token
    $codexAccount = [string]$codexAuth.tokens.account_id
    if ([string]::IsNullOrWhiteSpace($codexToken)) { throw "No Codex access_token in auth.json" }
    $body.codex_token = $codexToken
    if (-not [string]::IsNullOrWhiteSpace($codexAccount)) { $body.codex_account_id = $codexAccount }
    Write-Step "Codex token ready."
}

if ($wantCursor) {
    $body.cursor_token = Get-CursorToken
    Write-Step "Cursor token ready (decrypted session)."
}

if ($wantClaude) {
    $claudePath = Join-Path $env:USERPROFILE ".claude\.credentials.json"
    $claude = Refresh-ClaudeToken $claudePath
    if (-not $claude -or [string]::IsNullOrWhiteSpace($claude.Token)) {
        throw "No Claude OAuth token. Run: powershell -File tools\claude-google-login.ps1"
    }
    if ($claude.Token.StartsWith("sk-ant-sid")) {
        throw "Claude sessionKey cannot be used. Run claude-google-login.ps1 for sk-ant-oat."
    }
    $body.claude_token = $claude.Token
    if (-not [string]::IsNullOrWhiteSpace($claude.Org)) { $body.claude_org = $claude.Org }
    Write-Step "Claude token ready."
}

Write-Step "Pushing to $DeviceUrl/api/tokens ..."
$result = Invoke-RestMethod -Uri "$DeviceUrl/api/tokens" -Method Post -ContentType "application/x-www-form-urlencoded" -Body $body -TimeoutSec 30
if (-not $result.ok) { throw "Device rejected token update: $($result | ConvertTo-Json -Compress)" }
Write-Step ("Updated: codex={0} cursor={1} claude={2} refresh_queued={3}" -f `
    $result.codex_token_updated, $result.cursor_token_updated, $result.claude_token_updated, $result.refresh_queued)

Write-Step "Waiting for device refresh..."
$deadline = (Get-Date).AddSeconds(45)
$diag = $null
do {
    Start-Sleep -Seconds 5
    try {
        $diag = Get-Diagnostics
        $httpOk = @($diag.http | Where-Object { $_.detail -eq "ok" }).Count
        if ($diag.cursor.ok -and $diag.codex.ok -and ($diag.claude.ok -or $diag.claude.rate_limited)) { break }
        if ($httpOk -ge 2 -and ((Get-Date) -gt $deadline.AddSeconds(-15))) { break }
    } catch { }
} while ((Get-Date) -lt $deadline)
try {
    if (-not $diag) { $diag = Get-Diagnostics }
    Show-Diagnostics $diag
} catch {
    Write-Step "Diagnostics not ready yet: $($_.Exception.Message)"
}

Write-Host "Done. Re-run anytime with: powershell -File tools\sync-tokens.ps1"
