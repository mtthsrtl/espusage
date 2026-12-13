' Silent launcher for Task Scheduler — no console window.
' Usage: wscript.exe //B E:\espusage\tools\sync-tokens-hidden.vbs
Option Explicit
Dim sh, cmd
Set sh = CreateObject("WScript.Shell")
cmd = "powershell.exe -NoProfile -ExecutionPolicy Bypass -File ""E:\espusage\tools\sync-tokens.ps1"" -DeviceUrl http://192.168.178.123"
' 0 = hidden window, False = don't wait
sh.Run cmd, 0, False
