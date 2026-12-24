# Read-only. Print selected Windows Application Error events without user paths.
$apps = 'tlou-ii.exe', 'tlou-ii-l.exe', 'PsPcSdkUI.exe'
$found = 0
try {
    Get-WinEvent -FilterHashtable @{LogName='Application'; Id=1000; ProviderName='Application Error'} -ErrorAction Stop |
        ForEach-Object {
            $eventXml = [xml]$_.ToXml()
            $fields = @{}
            foreach ($item in $eventXml.Event.EventData.Data) {
                if ($item.Name) { $fields[$item.Name] = $item.InnerText }
            }
            if ($apps -contains $fields['AppName'] -and $found -lt 20) {
                $found++
                [pscustomobject]@{
                    HoraLocal = $_.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss')
                    UTC = $_.TimeCreated.ToUniversalTime().ToString('yyyy-MM-dd HH:mm:ss')
                    Proceso = $fields['AppName']
                    PID = $fields['ProcessId']
                    Modulo = $fields['ModuleName']
                    Excepcion = $fields['ExceptionCode']
                    Desplazamiento = $fields['FaultingOffset']
                }
            }
        } | Format-List
} catch {
    Write-Warning 'No se pudo consultar el registro de errores de aplicaciones.'
}
if (!$found) { Write-Output 'Sin eventos 1000 identificados. Consultar perfmon /rel.' }
