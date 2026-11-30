param([int]$Seconds = 0)
# Clicks "No"/"Não" on the game's "run in safe mode?" prompt and "Don't send"/"Não enviar relatório" on the crash
# reporter, so unattended test runs keep going. Uses UI Automation; loops for $Seconds (0 = one pass).
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
$root = [Windows.Automation.AutomationElement]::RootElement
$names = @('Não', 'No', 'Não enviar relatório', "Don't send report", "Don't Send")
$t0 = Get-Date
do {
    $wins = $root.FindAll([Windows.Automation.TreeScope]::Children, [Windows.Automation.Condition]::TrueCondition)
    foreach ($w in $wins) {
        $title = $w.Current.Name
        if ($title -notmatch 'modo seguro|safe mode|Relatar problema|Report|Last of Us') { continue }
        $btns = $w.FindAll([Windows.Automation.TreeScope]::Descendants,
            (New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::ControlTypeProperty, [Windows.Automation.ControlType]::Button)))
        foreach ($b in $btns) {
            if ($names -contains $b.Current.Name) {
                $b.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
                "clicked '$($b.Current.Name)' in '$title'"
            }
        }
    }
    if ($Seconds -gt 0) { Start-Sleep 1 }
} while (((Get-Date) - $t0).TotalSeconds -lt $Seconds)
