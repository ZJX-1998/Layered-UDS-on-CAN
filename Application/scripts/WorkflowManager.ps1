# WorkflowManager.ps1 | Resolve a local workflow, select its routes and dispatch it once.

<#
************************************************************************************************
* Function    : Import-DiagnosticWorkflow
* Description : Parse one named workflow and its literal metadata without running any workflow
*               code.
* Parameters  :
*   [I] Directory
*       Application workflow directory.
*   [I] Name
*       Base name without the Workflow.ps1 suffix. Paths and wildcards are not accepted.
* Return      : Definition, entry name and the parsed script retained for this run.
* Exceptions  : Missing or ambiguous files, parse errors, invalid declarations or a mismatched
*               entry point.
* Notes       : Workflow scripts are trusted local code. Only the selected script is loaded for
*               execution.
************************************************************************************************
#>
function Import-DiagnosticWorkflow([string]$Directory, [string]$Name) {
    if ($Name -notmatch '^[A-Za-z][A-Za-z0-9_]*$') {
        throw 'Use a workflow name containing letters, digits or underscores, starting with a letter.'
    }
    $files = @(Get-ChildItem -LiteralPath $Directory -File -Filter '*Workflow.ps1' -ErrorAction Stop)
    $selected = @($files | Where-Object { $_.Name -eq ($Name + 'Workflow.ps1') })
    if ($selected.Count -ne 1) {
        $available = ($files | ForEach-Object { $_.BaseName -replace 'Workflow$', '' }) -join ', '
        throw "Expected one workflow named '$Name'. Available workflows: [$available]."
    }
    $file = $selected[0]
    $canonicalName = $file.BaseName -replace 'Workflow$', ''
    $entry = 'Invoke-' + $file.BaseName
    $parseErrors = $null
    $tree = [System.Management.Automation.Language.Parser]::ParseFile($file.FullName, [ref]$null, [ref]$parseErrors)
    if ($parseErrors.Count) { throw "$($file.Name) contains syntax errors. $($parseErrors.Message -join ' ')" }

    # Require one data declaration followed by functions. Never dot-source a file during Validate.
    $statements = $tree.EndBlock.Statements
    if ($tree.ParamBlock -or $tree.BeginBlock -or $tree.ProcessBlock -or $tree.DynamicParamBlock -or
        $tree.EndBlock.Traps -or $statements.Count -lt 2 -or
        $statements[0] -isnot [System.Management.Automation.Language.AssignmentStatementAst] -or
        $statements[0].Left.Extent.Text -ne '$WorkflowDefinition' -or $statements[0].Operator -ne 'Equals' -or
        $statements[0].Right -isnot [System.Management.Automation.Language.CommandExpressionAst] -or
        $statements[0].Right.Expression -isnot [System.Management.Automation.Language.HashtableAst]) {
        throw "$($file.Name) must start with a literal WorkflowDefinition table followed by functions."
    }
    try { $definition = $statements[0].Right.Expression.SafeGetValue() }
    catch { throw "Use literal values in the WorkflowDefinition table in $($file.Name)." }
    foreach ($key in $definition.Keys) {
        if ($key -notin 'RequiredEcus','MinimumPduCapacity','FlashPackage','FunctionalRequests') { throw "Unknown workflow field '$key'." }
    }
    if ($definition['RequiredEcus'] -isnot [array]) {
        throw 'RequiredEcus must be an array. Use @() for selectable targets.'
    }
    if ($definition['MinimumPduCapacity'] -isnot [int] -or $definition.MinimumPduCapacity -lt 2) {
        throw 'MinimumPduCapacity must be an integer between 2 and 2147483647.'
    }
    if ($definition.ContainsKey('FunctionalRequests') -and $definition.FunctionalRequests -isnot [bool]) {
        throw 'FunctionalRequests must be a Boolean.'
    }
    if ($definition.ContainsKey('FlashPackage')) {
        if ($definition.RequiredEcus.Length -ne 1 -or $definition.FlashPackage -isnot [hashtable]) {
            throw 'A flash package requires exactly one fixed ECU.'
        }
        foreach ($field in 'Driver','Application','Algorithm') {
            $fileName = $definition.FlashPackage[$field]
            if ($fileName -isnot [string] -or $fileName -notmatch '^[A-Za-z0-9_][A-Za-z0-9_.-]*$') {
                throw "Invalid flash package file: $field."
            }
        }
    }
    $seen = @{}
    foreach ($item in $definition.RequiredEcus) {
        if ($item -isnot [string] -or !$item.Trim() -or $item -ne $item.Trim() -or $seen.ContainsKey($item)) {
            throw 'Invalid or duplicate ECU in RequiredEcus.'
        }
        $seen[$item] = $true
    }
    $functions = @{}
    foreach ($statement in $statements | Select-Object -Skip 1) {
        if ($statement -isnot [System.Management.Automation.Language.FunctionDefinitionAst] -or
            $statement.Name.Contains(':') -or $functions.ContainsKey($statement.Name)) {
            throw "Expected unique local function declarations in $($file.Name)."
        }
        $functions[$statement.Name] = $statement
    }
    if (!$functions.ContainsKey($entry)) { throw "Missing entry function '$entry' in $($file.Name)." }
    $parameters = $functions[$entry].Parameters
    if ($null -eq $parameters -and $functions[$entry].Body.ParamBlock) {
        $parameters = $functions[$entry].Body.ParamBlock.Parameters
    }
    $names = foreach ($parameter in $parameters) { $parameter.Name.VariablePath.UserPath }
    if (($names -join ',') -ne 'Clients,EcuNames,Journal') {
        throw "$entry requires the parameters Clients, EcuNames and Journal in that order."
    }
    return [pscustomobject]@{
        Name = $canonicalName
        Definition = $definition
        Entry = $entry
        Script = $tree.GetScriptBlock()
        Resources = $null
    }
}

<#
************************************************************************************************
* Function    : Select-WorkflowConfiguration
* Description : Select the clients, channels and devices required by one workflow from an
*               already parsed profile.
* Parameters  :
*   [I/O] Snapshot
*       Full configuration snapshot. Workflow issues are added to its validation list.
*   [I] WorkflowInfo
*       Parsed workflow returned by Import-DiagnosticWorkflow.
*   [I] EcuNames
*       Optional user selection for workflows with an empty RequiredEcus array.
* Return      : A filtered snapshot with the shared issue list and ordered TargetNames.
* Exceptions  : Do not register the result until Assert-DiagnosticConfiguration succeeds.
* Notes       : Hardware filtering does not skip the offline consistency checks on the original
*               configuration.
************************************************************************************************
#>
function Select-WorkflowConfiguration($Snapshot, $WorkflowInfo, [string[]]$EcuNames) {
    $definition = $WorkflowInfo.Definition
    $issues = $Snapshot.Issues
    $required = $definition.RequiredEcus
    if ($required.Length) {
        if ($EcuNames) { $issues.Add("Workflow '$($WorkflowInfo.Name)' uses fixed targets. Omit -Ecu.") }
    } else {
        if (!$EcuNames) { $issues.Add("Workflow '$($WorkflowInfo.Name)' requires -Ecu.") }
        $required = $EcuNames
    }

    $targets = [System.Collections.Generic.List[string]]::new()
    $selectedClients = [System.Collections.Generic.List[object]]::new()
    $selectedChannels = [ordered]@{}
    $selectedDevices = @{}
    $clientsByName = @{}
    foreach ($client in $Snapshot.Clients) { $clientsByName[$client.Spec.Name] = $client }
    $seen = @{}
    foreach ($item in $required) {
        $name = ([string]$item).Trim()
        if (!$name) { $issues.Add('An ECU name cannot be empty.'); continue }
        if ($seen.ContainsKey($name)) { $issues.Add("Duplicate workflow target '$name'."); continue }
        $seen[$name] = $true
        if (!$clientsByName.ContainsKey($name)) {
            # Avoid reporting a broken route as a missing ECU when its name is present.
            if ($null -ne $Snapshot.ConfiguredNames -and !$Snapshot.ConfiguredNames.ContainsKey($name)) {
                $issues.Add("ecus.json - Missing diagnostic target $name.")
            }
            continue
        }
        $client = $clientsByName[$name]
        $capacity = $client.Parameters.Settings.Capacity
        if (($capacity -is [int] -or $capacity -is [long]) -and $capacity -lt $definition.MinimumPduCapacity) {
            $issues.Add("ECU '$name' requires PduCapacity >= $($definition.MinimumPduCapacity) for $($WorkflowInfo.Name).")
        }
        if ($definition['FunctionalRequests'] -or $definition.ContainsKey('FlashPackage')) {
            # Check the selected functional ID even when the stored profile has KeepAlive disabled.
            $id = $client.Parameters.Ids['Functional']
            foreach ($other in $Snapshot.Clients) {
                if ($other.Channel.Name -eq $client.Channel.Name -and
                    ($id -eq $other.Parameters.Ids['Tx'] -or $id -eq $other.Parameters.Ids['Rx'])) {
                    $issues.Add("Functional ID for $name conflicts with a physical ID on $($client.Channel.Name).")
                }
            }
            $client.Parameters | Add-Member -NotePropertyName FunctionalRequests -NotePropertyValue $true -Force
            if ($definition.ContainsKey('FlashPackage')) {
                # Only this workflow snapshot uses functional concurrent TesterPresent.
                $client.Parameters.Settings.Uds['KeepAlive'] = 2
            }
        }
        $targets.Add($client.Spec.Name)
        $selectedClients.Add($client)
        $channel = $client.Channel
        $selectedChannels[$channel.Name] = $channel
        if ($channel.PhysicalDevice) { $selectedDevices[$channel.PhysicalDevice.Name] = $channel.PhysicalDevice }
    }
    if (!$targets.Count -and !$issues.Count) { $issues.Add('The workflow has no target ECUs.') }
    return [pscustomobject]@{
        Topology = [pscustomobject]@{
            PhysicalDevicesByName = $selectedDevices
            ChannelConfigsByName = $selectedChannels
            ChannelsReadable = $Snapshot.Topology.ChannelsReadable
        }
        Clients = $selectedClients
        Issues = $issues
        TargetNames = $targets.ToArray()
    }
}

<#
************************************************************************************************
* Function    : Invoke-DiagnosticWorkflow
* Description : Run the parsed workflow in a local function scope after the selected channels
*               have started.
* Parameters  :
*   [I] WorkflowInfo
*       Parsed workflow and entry point used during validation.
*   [I] Clients
*       Running clients indexed by name.
*   [I] EcuNames
*       Ordered names selected during preflight.
*   [I/O] Journal
*       Shared diagnostic transaction list.
* Return      : No pipeline output is expected from a workflow.
* Exceptions  : Workflow errors propagate to the entry script for cleanup and reporting.
* Notes       : Execute the same parsed script that passed validation. No second disk read is
*               needed.
************************************************************************************************
#>
function Invoke-DiagnosticWorkflow($WorkflowInfo, $Clients, [string[]]$EcuNames, $Journal) {
    # The validated images remain in memory. Workflow signatures stay compatible with Template.
    $WorkflowResources = $WorkflowInfo.Resources
    . $WorkflowInfo.Script
    $command = Get-Command -Name $WorkflowInfo.Entry -CommandType Function -ErrorAction Stop
    & $command -Clients $Clients -EcuNames $EcuNames -Journal $Journal
}
