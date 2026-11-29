param([Parameter(Mandatory)][int]$Chapter, [Parameter(Mandatory)][int]$Task)
# From the title screen: open the dev menu (Back+LS), go to Tasks > Play Task, pick chapter/task by index.
# Chapter index: 0 home, 1 military-city, 2 outskirts, 3 bills, 4 hunter-city, 5 suburbs, 6 tommys-dam, 7 university, 8 lakeside, 9 wild, 10 lab.
$pad = Join-Path $PSScriptRoot 'pad.ps1'
& $pad a:100 | Out-Null                    # leave "press any key"
Start-Sleep 2
& $pad back+ls:400 | Out-Null              # open dev menu
Start-Sleep 1
& $pad up:100, a:100, a:100 -GapMs 400 | Out-Null   # Tasks (last item) > Play Task
Start-Sleep 1.2
# The first d-pad press after opening Play Task is swallowed, so send one extra.
if ($Chapter -gt 0) { & $pad -Steps (@('down:60') * ($Chapter + 1)) -GapMs 90 | Out-Null }
& $pad a:100 | Out-Null
Start-Sleep 0.5
if ($Task -gt 0) { & $pad -Steps (@('down:60') * $Task) -GapMs 70 | Out-Null }
"cursor on chapter $Chapter task $Task (press A to load)"


