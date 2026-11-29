# Prints a sample screen used for the CI screenshot.
$e = [char]27
Write-Host -NoNewline "$e]0;nterm demo$([char]7)"
Write-Host "$e[1mnterm$e[0m - a tiny terminal for Windows   $e[2m(faint)$e[0m $e[4munderline$e[0m $e[9mstrike$e[0m"
Write-Host ""
$line = ""
for ($i = 0; $i -lt 16; $i++) { $line += "$e[48;5;${i}m   " }
Write-Host "$line$e[0m"
$line = ""
for ($i = 0; $i -lt 72; $i++) { $r = [int](255 * $i / 71); $line += "$e[48;2;$r;90;$(255 - $r)m " }
Write-Host "$line$e[0m"
Write-Host ""
Write-Host "$e[32mPS$e[0m $e[34mC:\work\nterm$e[0m> $e[33mgit$e[0m status"
Write-Host "On branch $e[36mmain$e[0m"
Write-Host "  $e[31mmodified:   src/win32.c$e[0m"
Write-Host "  $e[32mnew file:   nterm.ini$e[0m"
Write-Host ""
Write-Host "日本語の表示テスト：こんにちは、世界！ 全角ＡＢＣ 半角ｶﾀｶﾅ 漢字かな交じり文"
Write-Host "記号 → ★ ○ ◆  https://example.com/docs"
Write-Host "┌──────┬──────┐ ╔════╗ ┏━━━━┓ ╭────╮"
Write-Host "│ 罫線 │ test │ ║ OK ║ ┃ ok ┃ │ ok │   $e[32m█████████▌$e[90m░░░░░$e[0m 63%"
Write-Host "├──────┼──────┤ ╚════╝ ┗━━━━┛ ╰────╯   $e[36m▁▂▃▄▅▆▇█▇▆▅▄▃▂▁$e[0m"
Write-Host "└──────┴──────┘                         $e[33m▀▄▀▄ ▖▗▘▙▚▛▜▝▞▟ ▒▓$e[0m"
Write-Host ""
Write-Host -NoNewline "$e[32mPS$e[0m $e[34mC:\work\nterm$e[0m> "
Start-Sleep -Seconds 30
