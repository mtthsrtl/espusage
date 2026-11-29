param(
    [string]$DeviceUrl = "http://192.168.178.123",
    [ValidateSet("Codex", "Cursor", "Both", "All", "Claude")]
    [string]$Provider = "All",
    [string]$ApiKey
)

# Compatibility wrapper — prefer tools\sync-tokens.ps1 (Codex+Cursor+Claude, one shot).
$ErrorActionPreference = "Stop"
$map = switch ($Provider) {
    "Both" { "All" }
    "Codex" { "Codex" }
    "Cursor" { "Cursor" }
    "Claude" { "Claude" }
    default { "All" }
}
& "$PSScriptRoot\sync-tokens.ps1" -DeviceUrl $DeviceUrl -Provider $map -ApiKey $ApiKey
