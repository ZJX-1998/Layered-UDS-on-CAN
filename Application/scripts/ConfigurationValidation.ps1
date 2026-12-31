# ConfigurationValidation.ps1 | Read and validate one snapshot without loading any diagnostic libraries.

<#
************************************************************************************************
* Function    : Import-UdsProfile
* Description : Read one UTF-8 JSON profile.
* Parameters  :
*   [I] ConfigDir
*       Directory containing the profiles.
*   [I] Name
*       Base file name without the .json extension.
* Return      : One object for ecus.json, or one pipeline item per device or channel.
* Exceptions  : A missing or malformed file stops registration.
************************************************************************************************
#>
function Import-UdsProfile([string]$ConfigDir, [string]$Name) {
    $profilePath = Join-Path $ConfigDir "$Name.json"
    if (!(Test-Path -LiteralPath $profilePath -PathType Leaf)) { throw "Missing $profilePath." }
    $json = Get-Content -LiteralPath $profilePath -Encoding UTF8 -Raw -ErrorAction Stop
    if ([string]::IsNullOrWhiteSpace($json)) { throw "$Name.json is empty." }
    # Keep nested arrays and null items intact so malformed records can be identified by position.
    # Windows PowerShell 5.1 emits a top-level JSON array as one pipeline item.
    # Capture it first, then emit one record per item on both Windows PowerShell and PowerShell 7.
    # The ECU profile is a single object. Its nested Clients array stays intact.
    $options = @{ InputObject = $json; ErrorAction = 'Stop' }
    if ((Get-Command ConvertFrom-Json).Parameters.ContainsKey('NoEnumerate')) {
        $options.NoEnumerate = $true
    }
    try { $profileData = ConvertFrom-Json @options }
    catch { throw "$Name.json contains invalid JSON. $($_.Exception.Message)" }
    if ($Name -eq 'ecus') {
        if ($profileData -isnot [pscustomobject]) { throw 'ecus.json must contain a JSON object.' }
        return $profileData
    }
    if ($profileData -isnot [array] -and $profileData -isnot [pscustomobject]) {
        throw "$Name.json must contain device or channel records."
    }
    foreach ($entry in $profileData) { ,$entry }
}

<#
************************************************************************************************
* Function    : Get-CanProfileText
* Description : Read and trim one string without converting serial numbers to numeric values.
* Parameters  :
*   [I] Entry
*       Physical device, channel or ECU record from a JSON profile.
*   [I] Field
*       Property to read.
*   [I] Location
*       Profile and record identifier for validation errors.
*   [I] AllowEmpty
*       Allow an empty string to disable an optional enumeration filter.
* Return      : Trimmed string, preserving the case and leading zeros of serial numbers.
* Exceptions  : The property is missing, has a non-string value or is unexpectedly blank.
************************************************************************************************
#>
function Get-CanProfileText($Entry, [string]$Field, [string]$Location, [switch]$AllowEmpty) {
    $property = $Entry.PSObject.Properties[$Field]
    if ($null -eq $property -or $property.Value -isnot [string]) {
        throw "$Location requires a string field '$Field'."
    }
    $value = $property.Value.Trim()
    if (!$AllowEmpty -and !$value) { throw "$Location requires a nonempty '$Field'." }
    return $value
}

<#
************************************************************************************************
* Function    : Read-ProfileText
* Description : Read one text field and collect its error without skipping other fields.
* Parameters  :
*   [I] Entry
*       JSON record.
*   [I] Field
*       String property to read.
*   [I] Location
*       File and record identifier.
*   [I/O] Issues
*       Shared list of validation errors.
*   [I] AllowEmpty
*       Permit a blank filter value.
* Return      : Trimmed string or null if the field is invalid.
************************************************************************************************
#>
function Read-ProfileText($Entry, [string]$Field, [string]$Location, $Issues, [switch]$AllowEmpty) {
    try { Get-CanProfileText $Entry $Field $Location -AllowEmpty:$AllowEmpty }
    catch { $Issues.Add($_.Exception.Message) }
}

<#
************************************************************************************************
* Function    : Import-CanTopology
* Description : Read both hardware files independently and check device and channel references.
* Parameters  :
*   [I] ConfigDir
*       Directory containing physical_devices.json and physical_channels.json.
*   [I/O] Issues
*       Optional error list. When supplied, return partial indexes for further checks.
* Return      : A snapshot indexed by device and channel aliases. Use it for registration only
*               after validation succeeds.
* Exceptions  : Without an error list, all hardware profile errors are thrown together.
* Notes       : Enumerate uses only this hardware subset. A missing ECU file never prevents
*               discovery.
************************************************************************************************
#>
function Import-CanTopology([string]$ConfigDir, $Issues) {
    $standalone = $null -eq $Issues
    if ($standalone) { $Issues = [System.Collections.Generic.List[string]]::new() }
    $physicalDevicesByName = @{}
    $channelConfigsByName = [ordered]@{}
    $deviceRecords = $null
    $channelRecords = $null
    try {
        $deviceRecords = @(Import-UdsProfile $ConfigDir 'physical_devices')
        if (!$deviceRecords.Count) { $Issues.Add('No physical devices in physical_devices.json.') }
    } catch { $Issues.Add($_.Exception.Message) }
    try {
        $channelRecords = @(Import-UdsProfile $ConfigDir 'physical_channels')
        if (!$channelRecords.Count) { $Issues.Add('No physical channels in physical_channels.json.') }
    } catch { $Issues.Add($_.Exception.Message) }

    $index = 0
    foreach ($record in $deviceRecords) {
        $index++
        $location = "physical_devices.json (record $index)"
        if ($record -isnot [pscustomobject]) { $Issues.Add("$location must be an object."); continue }
        $name = Read-ProfileText $record 'Name' $location $Issues
        if ($name) { $location += " device '$name'" }
        $configuredBackend = Read-ProfileText $record 'Backend' $location $Issues
        $serial = Read-ProfileText $record 'Serial' $location $Issues -AllowEmpty
        $backendName = $null
        if ($configuredBackend) {
            switch ($configuredBackend) {
                'Vector' { $backendName = 'Vector' }
                'Peak' { $backendName = 'Peak' }
                'ControlCAN' { $backendName = 'ControlCAN' }
                'Kvaser' { $backendName = 'Kvaser' }
                default { $Issues.Add("$location has unknown backend '$configuredBackend'.") }
            }
        }
        if (!$name) { continue }
        if ($physicalDevicesByName.ContainsKey($name)) {
            $Issues.Add("$location - Duplicate physical device name '$name'.")
            continue
        }
        $physicalDevicesByName.Add($name, [pscustomobject]@{ Name = $name; Backend = $backendName; Serial = $serial })
    }

    $index = 0
    $selectors = [System.Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
    foreach ($record in $channelRecords) {
        $index++
        $location = "physical_channels.json (record $index)"
        if ($record -isnot [pscustomobject]) { $Issues.Add("$location must be an object."); continue }
        $name = Read-ProfileText $record 'Name' $location $Issues
        if ($name) { $location += " channel '$name'" }
        $fields = $record.PSObject.Properties
        if ($fields['Backend'] -or $fields['Serial']) {
            $Issues.Add("$location - Move Backend and Serial to physical_devices.json.")
        }
        if ($fields['Device'] -or $fields['Channel']) {
            $Issues.Add("$location - Rename Device to DeviceLabel and Channel to ChannelLabel.")
        }
        $alias = Read-ProfileText $record 'PhysicalDevice' $location $Issues
        $device = $null
        if ($alias -and $null -ne $deviceRecords) {
            $device = $physicalDevicesByName[$alias]
            # A spare adapter has no diagnostic dependency until a channel selects it.
            if (!$standalone -and $device -and $device.Backend -eq 'ControlCAN') {
                $Issues.Add("$location uses ControlCAN, which is supported only in Enumerate mode.")
            }
            if (!$device) {
                $choices = ($physicalDevicesByName.psbase.Keys | Sort-Object) -join ', '
                $Issues.Add("$location references unknown physical device '$alias'. Available devices: [$choices].")
            }
        }
        $deviceLabel = ''
        if ($fields['DeviceLabel']) {
            $deviceLabel = Read-ProfileText $record 'DeviceLabel' $location $Issues -AllowEmpty
        }
        $channelLabel = Read-ProfileText $record 'ChannelLabel' $location $Issues
        $bitrate = 0
        if (!$fields['Bitrate'] -or ($record.Bitrate -isnot [int] -and $record.Bitrate -isnot [long]) -or
            $record.Bitrate -lt 1 -or $record.Bitrate -gt [uint32]::MaxValue) {
            $Issues.Add("$location requires a positive integer Bitrate in bits per second.")
        } else { $bitrate = [uint32]$record.Bitrate }
        if (!$name) { continue }
        if ($channelConfigsByName.Contains($name)) {
            $Issues.Add("$location - Duplicate physical channel name '$name'.")
            continue
        }
        # Equal selectors cannot select distinct ports. Other ambiguities require real enumeration.
        if ($device -and $device.Backend -and $channelLabel -and $null -ne $device.Serial -and $null -ne $deviceLabel) {
            $selector = @($device.Backend, $device.Serial, $deviceLabel.ToUpperInvariant(),
                $channelLabel.ToUpperInvariant()) | ConvertTo-Json -Compress
            if ($selectors.ContainsKey($selector)) {
                $Issues.Add("$location - This port already belongs to physical channel '$($selectors[$selector])'.")
            } else { $selectors[$selector] = $name }
        }
        $channelConfigsByName.Add($name, [pscustomobject]@{
            Name = $name
            PhysicalDevice = $device
            DeviceAlias = $alias
            DeviceLabel = $deviceLabel
            ChannelLabel = $channelLabel
            Bitrate = $bitrate
        })
    }
    if ($standalone -and $Issues.Count) { throw ($Issues -join [Environment]::NewLine) }
    return [pscustomobject]@{
        PhysicalDevicesByName = $physicalDevicesByName
        ChannelConfigsByName = $channelConfigsByName
        ChannelsReadable = $null -ne $channelRecords
    }
}

<#
************************************************************************************************
* Function    : Merge-EcuSettings
* Description : Validate a UDS or TP section and merge it into a private copy of the inherited
*               settings.
* Parameters  :
*   [I] Inherited
*       Validated base values, or null for the Defaults section.
*   [I] Source
*       JSON object holding the section.
*   [I] Section
*       Uds or Tp.
*   [I] Location
*       Full record name for errors.
*   [I/O] Issues
*       Shared list of validation errors.
* Return      : Independent settings dictionary with numeric values and any applicable
*               overrides.
* Notes       : The field names and widths mirror DiagnosticHost.Timing and TpTiming. Explicit
*               zero overrides are preserved.
************************************************************************************************
#>
function Merge-EcuSettings($Inherited, $Source, [string]$Section, [string]$Location, $Issues) {
    $isDefault = $null -eq $Inherited
    $settings = if ($isDefault) { @{} } else { $Inherited.Clone() }
    if ($Section -eq 'Uds') {
        if ($isDefault) { $settings.KeepAlive = 0 }
        $limits = @{ KeepAlive = 2; TimingMode = 1; ResponseMode = 1 }
        $positive = 'P2','P2Star','P6','P6Star','P3Phys','P3Func','S3Client','TxTimeout','RequestTimeout'
        foreach ($field in ($positive + @('S3Server','DeltaP2','DeltaP2Star','DeltaP6','DeltaP6Star','MaxPending'))) {
            $limits[$field] = [uint32]::MaxValue
        }
    } else {
        $limits = @{ BS = 255; STmin = 255; WftMax = 255; Padding = 255 }
        $positive = 'NAs','NAr','NBs','NBr','NCs','NCr'
        foreach ($field in ($positive + @('SubmitTimeout','FunctionalNAs'))) { $limits[$field] = 65535 }
    }
    $property = $Source.PSObject.Properties[$Section]
    if (!$property -and !$isDefault) { return $settings }
    if (!$property -or $property.Value -isnot [pscustomobject]) {
        $Issues.Add("$Location.$Section must be a JSON object.")
        return $settings
    }
    $fields = $property.Value.PSObject.Properties
    foreach ($setting in $fields) {
        $key = $setting.Name
        $value = $setting.Value
        $path = "$Location.$Section.$key"
        if (!$limits.ContainsKey($key)) { $Issues.Add("Unknown field $path."); continue }
        $minimum = if ($key -in $positive) { 1 } else { 0 }
        if (($value -isnot [int] -and $value -isnot [long]) -or $value -lt $minimum -or $value -gt $limits[$key]) {
            $Issues.Add("$path must be an integer from $minimum to $($limits[$key]).")
            continue
        }
        if ($key -eq 'STmin' -and $value -gt 127 -and ($value -lt 241 -or $value -gt 249)) {
            $Issues.Add("$path must be 0..127 or 241..249.")
            continue
        }
        $settings[$key] = $value
    }
    if ($isDefault) {
        foreach ($key in ($limits.Keys | Sort-Object)) {
            if ($key -ne 'KeepAlive' -and !$fields[$key]) { $Issues.Add("Missing $Location.$Section.$key.") }
        }
    }
    return $settings
}

<#
************************************************************************************************
* Function    : Resolve-ProfileSettings
* Description : Check profile structure and capacity, then resolve both protocol sections.
* Parameters  :
*   [I] Source
*       Defaults or a client record.
*   [I] Inherited
*       Resolved defaults, or null when reading Defaults.
*   [I] Location
*       Profile location for diagnostics.
*   [I/O] Issues
*       Shared list of validation errors.
* Return      : Effective Uds, Tp and Capacity values for the current record.
************************************************************************************************
#>
function Resolve-ProfileSettings($Source, $Inherited, [string]$Location, $Issues) {
    foreach ($old in 'Flow','KeepAlive','Capacity') {
        if ($Source.PSObject.Properties[$old]) {
            $Issues.Add("$Location.$old is misplaced. Use Tp, Uds.KeepAlive and PduCapacity.")
        }
    }
    $capacity = if ($null -ne $Inherited) { $Inherited.Capacity } else { $null }
    if ($Source.PSObject.Properties['PduCapacity']) {
        $capacity = $Source.PduCapacity
        if (($capacity -isnot [int] -and $capacity -isnot [long]) -or $capacity -lt 2 -or $capacity -gt [int]::MaxValue) {
            $Issues.Add("$Location.PduCapacity must be an integer from 2 to 2147483647 bytes.")
        }
    } elseif ($null -eq $Inherited) { $Issues.Add("Missing $Location.PduCapacity.") }
    $baseUds = $null
    $baseTp = $null
    if ($null -ne $Inherited) { $baseUds = $Inherited.Uds; $baseTp = $Inherited.Tp }
    $uds = Merge-EcuSettings $baseUds $Source 'Uds' $Location $Issues
    $tp = Merge-EcuSettings $baseTp $Source 'Tp' $Location $Issues
    if ($null -ne $Inherited -and $uds['S3Server'] -and $uds['S3Client'] -ge $uds['S3Server']) {
        $Issues.Add("$Location.Uds.S3Client must be below S3Server when S3Server is nonzero.")
    }
    return [pscustomobject]@{ Uds = $uds; Tp = $tp; Capacity = $capacity }
}

<#
************************************************************************************************
* Function    : Get-ProfileDefaults
* Description : Check the ECU document and collect errors in the shared defaults once.
* Parameters  :
*   [I] Profile
*       Parsed ecus.json.
*   [I/O] Issues
*       Shared list of validation errors.
* Return      : Resolved defaults. Empty sections allow independent client checks after an
*               invalid root.
************************************************************************************************
#>
function Get-ProfileDefaults($Profile, $Issues) {
    foreach ($key in 'Uds','Tp','Flow','PduCapacity','KeepAlive') {
        if ($Profile.PSObject.Properties[$key]) { $Issues.Add("Unexpected root field ecus.json.$key. Use Defaults.") }
    }
    if (!$Profile.PSObject.Properties['Defaults'] -or $Profile.Defaults -isnot [pscustomobject]) {
        $Issues.Add('ecus.json requires a Defaults object.')
        return [pscustomobject]@{ Uds = @{}; Tp = @{}; Capacity = $null }
    }
    return Resolve-ProfileSettings $Profile.Defaults $null 'ecus.json Defaults' $Issues
}

<#
************************************************************************************************
* Function    : Resolve-EcuParameters
* Description : Validate all three CAN identifiers and merge this client with the defaults.
* Parameters  :
*   [I] Defaults
*       Validated defaults.
*   [I] Spec
*       Parsed client record.
*   [I] Location
*       Record label for error output.
*   [I/O] Issues
*       Shared list of validation errors.
* Return      : Numeric identifiers and independent settings, ready for conversion after
*               validation.
************************************************************************************************
#>
function Resolve-EcuParameters($Defaults, $Spec, [string]$Location, $Issues) {
    $settings = Resolve-ProfileSettings $Spec $Defaults $Location $Issues
    $ids = @{}
    foreach ($key in 'Tx','Rx','Functional') {
        $field = $Spec.PSObject.Properties[$key]
        if (!$field -or $field.Value -isnot [string] -or $field.Value -notmatch '^0x[0-9a-f]{1,8}$' -or
            [Convert]::ToUInt32($field.Value.Substring(2), 16) -gt 0x1FFFFFFF) {
            $Issues.Add("$Location.$key must be a hexadecimal CAN ID from 0x0 to 0x1FFFFFFF.")
            continue
        }
        $ids[$key] = [Convert]::ToUInt32($field.Value.Substring(2), 16)
    }
    return [pscustomobject]@{ Ids = $ids; Settings = $settings }
}

<#
************************************************************************************************
* Function    : Test-DiagnosticConfiguration
* Description : Check the complete device, channel and ECU graph before loading any native
*               module.
* Parameters  :
*   [I] ConfigDir
*       Directory containing all three JSON profiles.
* Return      : A snapshot of the topology, configured names, clients and validation issues.
*               Never register a snapshot that contains issues.
* Notes       : Collect independent errors in file order. Skip dependent lookups when their
*               source file cannot be parsed.
************************************************************************************************
#>
function Test-DiagnosticConfiguration([string]$ConfigDir) {
    $issues = [System.Collections.Generic.List[string]]::new()
    $clients = [System.Collections.Generic.List[object]]::new()
    $topology = Import-CanTopology $ConfigDir $issues
    $channels = $topology.ChannelConfigsByName
    $devices = $topology.PhysicalDevicesByName
    $result = [pscustomobject]@{
        Topology = $topology
        Clients = $clients
        Issues = $issues
        ConfiguredNames = $null
    }
    try { $profileData = Import-UdsProfile $ConfigDir 'ecus' }
    catch { $issues.Add($_.Exception.Message); return $result }

    $defaults = Get-ProfileDefaults $profileData $issues
    if (!$profileData.PSObject.Properties['Clients'] -or $profileData.Clients -isnot [array]) {
        $issues.Add('ecus.json must contain a Clients array.')
        return $result
    }
    $seenNames = @{}
    $result.ConfiguredNames = $seenNames
    $usedChannels = @{}
    $routes = @{}
    $index = 0
    foreach ($spec in $profileData.Clients) {
        $location = "ecus.json Clients[$index]"
        $index++
        if ($spec -isnot [pscustomobject]) { $issues.Add("$location must be an object."); continue }
        $name = Read-ProfileText $spec 'Name' $location $issues
        if ($name) {
            $location += " ECU '$name'"
            if ($seenNames.ContainsKey($name)) { $issues.Add("$location - Duplicate ECU name '$name'.") }
            $seenNames[$name] = $true
            $spec.Name = $name
        }
        if ($spec.PSObject.Properties['Bus']) {
            $issues.Add("$location uses the obsolete Bus field. Rename it to PhysicalChannel in ecus.json.")
        }
        $ref = Read-ProfileText $spec 'PhysicalChannel' $location $issues
        $parameters = Resolve-EcuParameters $defaults $spec $location $issues
        if (!$ref -or !$topology.ChannelsReadable) { continue }
        if (!$channels.Contains($ref)) {
            if ($devices.ContainsKey($ref)) {
                $options = @($channels.psbase.Values | Where-Object { $_.DeviceAlias -eq $ref } |
                    ForEach-Object { $_.Name })
                $labels = if ($options.Count) { $options -join ', ' } else { '(none)' }
                $issues.Add("$location - PhysicalChannel '$ref' is a device alias. Channels on this device: $labels.")
            } else {
                $choices = $channels.psbase.Keys -join ', '
                $issues.Add("$location references unknown physical channel '$ref'. Available channels: [$choices].")
            }
            continue
        }
        $channel = $channels[$ref]
        $usedChannels[$ref] = $true
        # The TP manager owns physical IDs per channel. Functional links can share an ID.
        if (!$routes.ContainsKey($ref)) { $routes[$ref] = @{} }
        $byId = $routes[$ref]
        foreach ($field in 'Tx','Rx','Functional') {
            if (!$parameters.Ids.ContainsKey($field)) { continue }
            if ($field -eq 'Functional' -and $parameters.Settings.Uds['KeepAlive'] -ne 2) { continue }
            $id = '0x{0:X}' -f $parameters.Ids[$field]
            if ($byId.ContainsKey($id)) {
                if ($field -eq 'Functional' -and $byId[$id].Field -eq 'Functional') { continue }
                $issues.Add("$location.$field conflicts with $($byId[$id].Owner) on '$ref' at CAN ID $id.")
            } else {
                $byId[$id] = @{ Field = $field; Owner = "$location.$field" }
            }
        }
        $clients.Add([pscustomobject]@{ Spec = $spec; Channel = $channel; Parameters = $parameters })
    }
    if (!$index) { $issues.Add('ecus.json must define at least one ECU.') }
    foreach ($key in $channels.psbase.Keys) {
        if (!$usedChannels.ContainsKey($key)) {
            $issues.Add("physical_channels.json - PhysicalChannel '$key' has no ECU. Assign a client or remove the channel.")
        }
    }
    return $result
}

<#
************************************************************************************************
* Function    : Assert-DiagnosticConfiguration
* Description : Display all validation errors or confirm the resolved routes for one run.
* Parameters  :
*   [I] Snapshot
*       Result of Test-DiagnosticConfiguration.
*   [I] ShowRoutes
*       Print resolved ECU routes in standalone Validate mode.
* Return      : None. Messages go to the host without changing the success pipeline.
* Exceptions  : One terminating error after the complete error list if validation fails.
************************************************************************************************
#>
function Assert-DiagnosticConfiguration($Snapshot, [switch]$ShowRoutes) {
    $count = $Snapshot.Issues.Count
    if ($count) {
        foreach ($issue in $Snapshot.Issues) { Write-Host "[ERROR] $issue" -ForegroundColor Red }
        throw "Validation failed with $count error(s). No diagnostic libraries were loaded."
    }
    if ($ShowRoutes) {
        foreach ($client in $Snapshot.Clients) {
            $device = $client.Channel.PhysicalDevice
            Write-Host ("[ROUTE] ECU={0} PhysicalChannel={1} PhysicalDevice={2} Backend={3} Serial='{4}' ChannelLabel='{5}'" -f
                $client.Spec.Name, $client.Channel.Name, $device.Name, $device.Backend,
                $device.Serial, $client.Channel.ChannelLabel)
        }
    }
    Write-Host ('[VALIDATE] PASS PhysicalDevices={0} PhysicalChannels={1} ECUs={2} Errors=0' -f
        $Snapshot.Topology.PhysicalDevicesByName.psbase.Count,
        $Snapshot.Topology.ChannelConfigsByName.psbase.Count, $Snapshot.Clients.Count)
}
