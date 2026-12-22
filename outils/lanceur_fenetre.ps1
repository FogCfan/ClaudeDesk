# Fenetre a un ou deux boutons pour le lanceur (textes passes par l'environnement).
# Code de sortie : 0 = premier bouton, 1 = second ou fenetre fermee.
# Pas de guillemets doubles ici : le contenu est passe tel quel a powershell -Command.
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[System.Windows.Forms.Application]::EnableVisualStyles()

$f = New-Object System.Windows.Forms.Form
$f.Text = $env:LANCEUR_TITRE
$f.AutoSize = $true
$f.AutoSizeMode = 'GrowAndShrink'
$f.StartPosition = 'CenterScreen'
$f.FormBorderStyle = 'FixedDialog'
$f.MaximizeBox = $false
$f.MinimizeBox = $false
$f.TopMost = $true
$f.Font = New-Object System.Drawing.Font('Segoe UI', 10)

$p = New-Object System.Windows.Forms.FlowLayoutPanel
$p.FlowDirection = 'TopDown'
$p.AutoSize = $true
$p.WrapContents = $false
$p.Padding = New-Object System.Windows.Forms.Padding(16)

$t = New-Object System.Windows.Forms.Label
$t.Text = $env:LANCEUR_MESSAGE
$t.AutoSize = $true
$t.UseMnemonic = $false
$t.MaximumSize = New-Object System.Drawing.Size(520, 0)
$p.Controls.Add($t)

$b = New-Object System.Windows.Forms.FlowLayoutPanel
$b.AutoSize = $true
$b.Margin = New-Object System.Windows.Forms.Padding(0, 16, 0, 0)

$oui = New-Object System.Windows.Forms.Button
$oui.Text = $env:LANCEUR_OUI
$oui.AutoSize = $true
$oui.DialogResult = 'Yes'
$b.Controls.Add($oui)
$f.AcceptButton = $oui

if ($env:LANCEUR_NON) {
    $non = New-Object System.Windows.Forms.Button
    $non.Text = $env:LANCEUR_NON
    $non.AutoSize = $true
    $non.DialogResult = 'No'
    $b.Controls.Add($non)
    $f.CancelButton = $non
}

$p.Controls.Add($b)
$f.Controls.Add($p)
if ($f.ShowDialog() -eq 'Yes') { exit 0 } else { exit 1 }
