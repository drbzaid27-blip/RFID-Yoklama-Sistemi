@echo off
setlocal DisableDelayedExpansion
title Yoklama Sistemi
set "YOKLAMA_LAUNCHER_FILE=%~f0"
set "YOKLAMA_LAUNCHER_ARGUMENT=%~1"
if not exist "%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" (
  echo Windows PowerShell gereklidir. Wi-Fi bulunan Windows 7 veya daha yeni bir bilgisayar kullanin.
  echo Kapatmak icin bir tusa basin...
  pause >nul
  exit /b 1
)
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -Command "try { $text=[IO.File]::ReadAllText($env:YOKLAMA_LAUNCHER_FILE,[Text.Encoding]::UTF8); $marker='###YOKLAMA_'+'POWERSHELL###'; $pos=$text.IndexOf($marker); if($pos -lt 0){throw 'Baslatici icerigi bulunamadi.'}; & ([scriptblock]::Create($text.Substring($pos+$marker.Length))) } catch { Write-Host 'Baslatici yuklenemedi. Windows PowerShell ve dosya butunlugunu kontrol edin.'; exit 1 }"
set "YOKLAMA_EXIT_CODE=%errorlevel%"
if not "%YOKLAMA_EXIT_CODE%"=="0" (
  echo Kapatmak icin bir tusa basin...
  pause >nul
)
exit /b %YOKLAMA_EXIT_CODE%
###YOKLAMA_POWERSHELL###
Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = New-Object Text.UTF8Encoding($false) } catch { }
$Ssid = 'Yoklama Sistemi'
$SiteUrl = 'http://192.168.4.1/'

# Tek başına taşınabilir dosya. Düzenlenen kimlik bilgileri geçici bağlantı için
# yalnızca bellekte kullanılır. Profil değişimi, şifre dosyası veya yönetici izni gerekmez.
Add-Type -AssemblyName System.Web.Extensions
$nativeSource = @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;
using System.Xml;

public sealed class YoklamaWifi : IDisposable
{
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct Adapter
    {
        public Guid Id;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
        public string Description;
        public int State;
    }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct Profile
    {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
        public string Name;
        public uint Flags;
    }
    [StructLayout(LayoutKind.Sequential)]
    private struct Dot11Ssid
    {
        public uint Length;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32)]
        public byte[] Bytes;
    }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct Connection
    {
        public int Mode;
        [MarshalAs(UnmanagedType.LPWStr)]
        public string Profile;
        public IntPtr Ssid;
        public IntPtr Bssids;
        public int BssType;
        public uint Flags;
    }
    [DllImport("wlanapi.dll")]
    private static extern uint WlanOpenHandle(uint version, IntPtr reserved, out uint negotiated, out IntPtr handle);
    [DllImport("wlanapi.dll")]
    private static extern uint WlanCloseHandle(IntPtr handle, IntPtr reserved);
    [DllImport("wlanapi.dll")]
    private static extern uint WlanEnumInterfaces(IntPtr handle, IntPtr reserved, out IntPtr list);
    [DllImport("wlanapi.dll")]
    private static extern void WlanFreeMemory(IntPtr memory);
    [DllImport("wlanapi.dll")]
    private static extern uint WlanGetProfileList(IntPtr handle, ref Guid id, IntPtr reserved, out IntPtr list);
    [DllImport("wlanapi.dll", CharSet = CharSet.Unicode)]
    private static extern uint WlanGetProfile(IntPtr handle, ref Guid id, string name, IntPtr reserved,
        out IntPtr xml, ref uint flags, out uint access);
    [DllImport("wlanapi.dll", CharSet = CharSet.Unicode)]
    private static extern uint WlanConnect(IntPtr handle, ref Guid id, ref Connection connection, IntPtr reserved);
    [DllImport("wlanapi.dll")]
    private static extern uint WlanQueryInterface(IntPtr handle, ref Guid id, int opcode, IntPtr reserved,
        out uint size, out IntPtr data, out uint valueType);

    private IntPtr handle = IntPtr.Zero;
    private bool profileReadIncomplete;
    public bool ProfileReadIncomplete { get { return profileReadIncomplete; } }
    public YoklamaWifi()
    {
        uint version;
        uint error = WlanOpenHandle(2, IntPtr.Zero, out version, out handle);
        if (error != 0) throw new Win32Exception((int)error, "Windows Wi-Fi hizmetine erişilemiyor (" + error + ").");
    }
    public void Dispose()
    {
        if (handle != IntPtr.Zero) { WlanCloseHandle(handle, IntPtr.Zero); handle = IntPtr.Zero; }
    }
    private static IntPtr At(IntPtr pointer, int offset)
    {
        return new IntPtr(pointer.ToInt64() + offset);
    }
    public Adapter[] GetAdapters()
    {
        IntPtr list = IntPtr.Zero;
        uint error = WlanEnumInterfaces(handle, IntPtr.Zero, out list);
        if (error != 0) throw new Win32Exception((int)error, "Wi-Fi işlemi tamamlanamadı (hata kodu: " + error + ").");
        try
        {
            int count = Marshal.ReadInt32(list);
            if (count < 0 || count > 64) throw new InvalidOperationException("Wi-Fi bağdaştırıcı listesi geçersiz.");
            Adapter[] adapters = new Adapter[count];
            int size = Marshal.SizeOf(typeof(Adapter));
            for (int i = 0; i < count; i++)
                adapters[i] = (Adapter)Marshal.PtrToStructure(At(list, 8 + i * size), typeof(Adapter));
            return adapters;
        }
        finally { if (list != IntPtr.Zero) WlanFreeMemory(list); }
    }
    public static bool ProfileMatchesSsid(string xml, string ssid)
    {
        if (String.IsNullOrEmpty(xml) || String.IsNullOrEmpty(ssid)) return false;
        if (xml.IndexOf("<!DOCTYPE", StringComparison.OrdinalIgnoreCase) >= 0) return false;
        try
        {
            XmlDocument doc = new XmlDocument();
            doc.XmlResolver = null;
            doc.LoadXml(xml);
            XmlNodeList nodes = doc.SelectNodes("/*[local-name()='WLANProfile']/*[local-name()='SSIDConfig']/*[local-name()='SSID']");
            string expected = BitConverter.ToString(Encoding.UTF8.GetBytes(ssid)).Replace("-", "");
            foreach (XmlNode node in nodes)
            {
                XmlNode hex = node.SelectSingleNode("*[local-name()='hex']");
                if (hex != null)
                {
                    if (String.Equals(hex.InnerText.Trim(), expected, StringComparison.OrdinalIgnoreCase)) return true;
                    continue;
                }
                XmlNode name = node.SelectSingleNode("*[local-name()='name']");
                if (name != null && String.Equals(name.InnerText, ssid, StringComparison.Ordinal)) return true;
            }
            return false;
        }
        catch (XmlException) { return false; }
    }
    public string[] FindSavedProfiles(Guid id, string ssid)
    {
        List<string> matching = new List<string>();
        IntPtr list = IntPtr.Zero;
        uint error = WlanGetProfileList(handle, ref id, IntPtr.Zero, out list);
        if (error != 0) throw new Win32Exception((int)error, "Wi-Fi işlemi tamamlanamadı (hata kodu: " + error + ").");
        try
        {
            int count = Marshal.ReadInt32(list);
            if (count < 0 || count > 4096) throw new InvalidOperationException("Kayıtlı Wi-Fi profili listesi geçersiz.");
            int size = Marshal.SizeOf(typeof(Profile));
            for (int i = 0; i < count; i++)
            {
                Profile profile = (Profile)Marshal.PtrToStructure(At(list, 8 + i * size), typeof(Profile));
                IntPtr text = IntPtr.Zero;
                uint flags = 0; // Düz metin şifre materyalini asla isteme veya dışa aktarma.
                uint access;
                error = WlanGetProfile(handle, ref id, profile.Name, IntPtr.Zero, out text, ref flags, out access);
                if (error != 0) { profileReadIncomplete = true; continue; }
                try
                {
                    if (ProfileMatchesSsid(Marshal.PtrToStringUni(text), ssid)) matching.Add(profile.Name);
                }
                finally { if (text != IntPtr.Zero) WlanFreeMemory(text); }
            }
        }
        finally { if (list != IntPtr.Zero) WlanFreeMemory(list); }
        return matching.ToArray();
    }
    public string LegacyConnectedSsid(Guid id)
    {
        // Yalnızca yalnızca-SSID destekli WinRT API'si olmayan eski Windows sürümlerinde kullanılır.
        IntPtr data = IntPtr.Zero;
        uint size, valueType;
        uint error = WlanQueryInterface(handle, ref id, 7, IntPtr.Zero, out size, out data, out valueType);
        if (error == 5023) return String.Empty; // Sorgu sırasında bağlantı kesildi.
        if (error != 0) throw new Win32Exception((int)error, "Wi-Fi işlemi tamamlanamadı (hata kodu: " + error + ").");
        try
        {
            // Durum + bağlantı modu + WCHAR profile[256] alanları DOT11_SSID'den önce gelir.
            if (size < 556 || Marshal.ReadInt32(data) != 1) return String.Empty;
            int length = Marshal.ReadInt32(data, 520);
            if (length < 1 || length > 32) return String.Empty;
            byte[] bytes = new byte[length];
            Marshal.Copy(At(data, 524), bytes, 0, length);
            return Encoding.UTF8.GetString(bytes);
        }
        finally { if (data != IntPtr.Zero) WlanFreeMemory(data); }
    }
    public static string OpenProfileXml(string ssid)
    {
        return TemporaryProfileXml(ssid, String.Empty);
    }
    public static bool IsValidSsid(string ssid)
    {
        if (String.IsNullOrEmpty(ssid) || ssid.Trim().Length == 0) return false;
        foreach (char ch in ssid) if (Char.IsControl(ch)) return false;
        try { return new UTF8Encoding(false, true).GetByteCount(ssid) <= 32; }
        catch (EncoderFallbackException) { return false; }
    }
    public static bool IsValidPassword(string password)
    {
        if (String.IsNullOrEmpty(password)) return true;
        if (password.Length < 8 || password.Length > 63) return false;
        foreach (char ch in password) if (ch < 32 || ch > 126) return false;
        return true;
    }
    public static string TemporaryProfileXml(string ssid, string password)
    {
        if (!IsValidSsid(ssid)) throw new ArgumentException("Wi-Fi adı 1-32 UTF-8 bayt olmalı ve denetim karakteri içermemelidir.");
        if (!IsValidPassword(password)) throw new ArgumentException("Şifreyi boş bırakın veya 8-63 yazdırılabilir ASCII karakteri kullanın.");
        byte[] bytes = Encoding.UTF8.GetBytes(ssid);
        string name = System.Security.SecurityElement.Escape(ssid);
        string hex = BitConverter.ToString(bytes).Replace("-", "");
        bool open = String.IsNullOrEmpty(password);
        string security = "<authEncryption><authentication>" + (open ? "open" : "WPA2PSK") +
            "</authentication><encryption>" + (open ? "none" : "AES") + "</encryption>" +
            "<useOneX>false</useOneX></authEncryption>";
        if (!open) security += "<sharedKey><keyType>passPhrase</keyType><protected>false</protected><keyMaterial>" +
            System.Security.SecurityElement.Escape(password) + "</keyMaterial></sharedKey>";
        return "<?xml version=\"1.0\"?><WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">" +
            "<name>Yoklama geçici bağlantı</name><SSIDConfig><SSID><hex>" + hex + "</hex><name>" + name +
            "</name></SSID></SSIDConfig><connectionType>ESS</connectionType><connectionMode>manual</connectionMode>" +
            "<MSM><security>" + security + "</security></MSM></WLANProfile>";
    }
    private uint Connect(Guid id, string ssid, string profile, int mode)
    {
        byte[] bytes = Encoding.UTF8.GetBytes(ssid);
        if (bytes.Length == 0 || bytes.Length > 32) throw new ArgumentException("Wi-Fi adı geçersiz.");
        Dot11Ssid target = new Dot11Ssid();
        target.Length = (uint)bytes.Length;
        target.Bytes = new byte[32];
        Array.Copy(bytes, target.Bytes, bytes.Length);
        IntPtr targetPointer = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(Dot11Ssid)));
        try
        {
            Marshal.StructureToPtr(target, targetPointer, false);
            Connection connection = new Connection();
            connection.Mode = mode;
            connection.Profile = profile;
            connection.Ssid = targetPointer;
            connection.Bssids = IntPtr.Zero;
            connection.BssType = 1; // Altyapı modu; ad-hoc ağ keşfi yok.
            connection.Flags = 0; // Gizlilik ayarlarını asla yok sayma ve keşif profilini kalıcı olarak kaydetme.
            return WlanConnect(handle, ref id, ref connection, IntPtr.Zero);
        }
        finally { Marshal.FreeHGlobal(targetPointer); }
    }
    public uint ConnectSaved(Guid id, string ssid, string profile)
    {
        return Connect(id, ssid, profile, 0);
    }
    public uint ConnectOpenTemporary(Guid id, string ssid)
    {
        return Connect(id, ssid, OpenProfileXml(ssid), 1);
    }
    public uint ConnectTemporary(Guid id, string ssid, string password)
    {
        return Connect(id, ssid, TemporaryProfileXml(ssid, password), 1);
    }
}
'@
Add-Type -TypeDefinition $nativeSource -ReferencedAssemblies System.dll,System.Xml.dll

function Test-YoklamaResponse {
    param([string]$ContentType, [string]$Body)
    if ([String]::IsNullOrEmpty($ContentType) -or -not [String]::Equals($ContentType.Split(';')[0].Trim(), 'application/json', [StringComparison]::OrdinalIgnoreCase)) { return $false }
    try {
        $serializer = New-Object System.Web.Script.Serialization.JavaScriptSerializer
        $data = $serializer.DeserializeObject($Body)
        if (-not ($data -is [Collections.IDictionary])) { return $false }
        foreach ($key in @('ok','adminExists','rc522Version','rfidCardReadCount','attendanceActive')) {
            if (-not $data.ContainsKey($key)) { return $false }
        }
        return (($data['ok'] -is [bool]) -and $data['ok'] -and ($data['adminExists'] -is [bool]) -and
            ($data['attendanceActive'] -is [bool]) -and ($data['rc522Version'] -is [string]) -and
            (($data['rfidCardReadCount'] -is [int]) -or ($data['rfidCardReadCount'] -is [long])) -and
            ([long]$data['rfidCardReadCount'] -ge 0))
    } catch { return $false }
}
function Get-YoklamaConnectedAdapterIds {
    param([string]$TargetSsid = $Ssid)
    # Windows 10/11: konum izni gerektiren BSSID API'si olmadan yalnızca SSID sorgula.
    # Windows 7'deki PowerShell 2'nin ayrıştırabilmesi için WinRT sözdizimini dize içinde tut.
    try {
        $code = '[Windows.Networking.Connectivity.NetworkInformation,Windows.Networking.Connectivity,ContentType=WindowsRuntime]::GetConnectionProfiles()'
        $profiles = @(& ([scriptblock]::Create($code)))
        foreach ($profile in $profiles) {
            if ($profile.IsWlanConnectionProfile -and [int]$profile.GetNetworkConnectivityLevel() -gt 0 -and
                [String]::Equals($profile.WlanConnectionProfileDetails.GetConnectedSsid(), $TargetSsid, [StringComparison]::Ordinal)) {
                Write-Output $profile.NetworkAdapter.NetworkAdapterId.ToString()
            }
        }
        return
    } catch {
        # Modern gizlilik denetimleri bir BSSID sorgusuyla aşılmamalıdır.
        if ([Environment]::OSVersion.Version.Major -ge 10) { return }
    }
    $legacyClient = $null
    try {
        $legacyClient = New-Object YoklamaWifi
        foreach ($adapter in $legacyClient.GetAdapters()) {
            if ($adapter.State -eq 1 -and [String]::Equals($legacyClient.LegacyConnectedSsid($adapter.Id), $TargetSsid, [StringComparison]::Ordinal)) {
                Write-Output $adapter.Id.ToString()
            }
        }
    } catch { }
    finally { if ($null -ne $legacyClient) { $legacyClient.Dispose() } }
}
function Test-YoklamaReady {
    param([string]$TargetSsid = $Ssid)
    # Hedef SSID'ye gerçek bir bağlantı ve RFID'ye özgü bir yanıt
    # gereklidir. Kabul edilen bir bağlantı komutu veya internet erişimi yeterli değildir.
    $connectedIds = @(Get-YoklamaConnectedAdapterIds $TargetSsid)
    if ($connectedIds.Length -eq 0) { return $false }
    $targetPath = $false
    $overlap = $false
    foreach ($adapter in [Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces()) {
        if ($adapter.OperationalStatus -ne [Net.NetworkInformation.OperationalStatus]::Up) { continue }
        $isTarget = $false
        foreach ($id in $connectedIds) { if ([String]::Equals($adapter.Id.Trim('{}'), $id.Trim('{}'), [StringComparison]::OrdinalIgnoreCase)) { $isTarget = $true; break } }
        try {
            $properties = $adapter.GetIPProperties()
            foreach ($address in $properties.UnicastAddresses) {
                if ($address.Address.AddressFamily -eq [Net.Sockets.AddressFamily]::InterNetwork -and
                    $address.Address.ToString().StartsWith('192.168.4.')) {
                    if ($isTarget) { $targetPath = $true } else { $overlap = $true }
                }
            }
        } catch { }
    }
    if (-not $targetPath) { return $false }
    if ($overlap) { throw 'Başka bir etkin ağ da 192.168.4.x kullanıyor. Çakışan ağ bağlantısını kapatıp yeniden deneyin.' }
    $response = $null
    $reader = $null
    try {
        $request = [Net.HttpWebRequest]::Create($SiteUrl + 'api/status')
        $request.Proxy = $null
        $request.AllowAutoRedirect = $false
        $request.KeepAlive = $false
        $request.Timeout = 1500
        $request.ReadWriteTimeout = 1500
        $response = $request.GetResponse()
        if ([int]$response.StatusCode -ne 200) { return $false }
        $reader = New-Object IO.StreamReader($response.GetResponseStream(), [Text.Encoding]::UTF8)
        $buffer = New-Object char[] 16384
        $count = 0
        while ($count -lt $buffer.Length) {
            $n = $reader.Read($buffer, $count, $buffer.Length - $count)
            if ($n -eq 0) { break }
            $count += $n
        }
        $body = New-Object string($buffer, 0, $count)
        return (Test-YoklamaResponse $response.ContentType $body)
    } catch { return $false }
    finally {
        if ($null -ne $reader) { $reader.Close() }
        if ($null -ne $response) { $response.Close() }
    }
}
function Wait-YoklamaReady {
    param([int]$Seconds, [string]$TargetSsid = $Ssid)
    $watch = [Diagnostics.Stopwatch]::StartNew()
    while ($watch.Elapsed.TotalSeconds -lt $Seconds) {
        if (Test-YoklamaReady $TargetSsid) { return $true }
        Start-Sleep -Milliseconds 800
    }
    return $false
}
function Open-Yoklama {
    Write-Host 'Bağlantı kuruldu. Yoklama Sistemi açılıyor...'
    Start-Process $SiteUrl
}
function Select-YoklamaPlans {
    param([object[]]$Saved, [object[]]$Temporary, [bool]$Incomplete)
    # Herhangi bir bağdaştırıcıdaki korumalı kayıtlı ağ, başka bir bağdaştırıcıdaki aynı adlı
    # açık ağa asla geri dönmemelidir. Bilinmeyen profiller güvenli tarafta değerlendirilir.
    if ($Saved.Length -gt 0) { return $Saved }
    if (-not $Incomplete) { return $Temporary }
}
function Test-YoklamaPassword {
    param([Security.SecureString]$Password)
    if ($null -eq $Password) { return $false }
    if ($Password.Length -eq 0) { return $true }
    if ($Password.Length -lt 8 -or $Password.Length -gt 63) { return $false }
    $pointer = [IntPtr]::Zero
    try {
        $pointer = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($Password)
        for ($i = 0; $i -lt $Password.Length; $i++) {
            $value = [Runtime.InteropServices.Marshal]::ReadInt16($pointer, $i * 2)
            if ($value -lt 32 -or $value -gt 126) { return $false }
        }
        return $true
    } finally {
        if ($pointer -ne [IntPtr]::Zero) { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($pointer) }
    }
}
function Read-YoklamaSettings {
    param([string]$CurrentSsid)
    while ($true) {
        $name = Read-Host ('Yeni Wi-Fi adı [Enter: ' + $CurrentSsid + ']')
        if ([String]::IsNullOrEmpty($name)) { $name = $CurrentSsid }
        if ([YoklamaWifi]::IsValidSsid($name)) { break }
        Write-Host 'Wi-Fi adı 1-32 UTF-8 bayt olmalı ve denetim karakteri içermemelidir.'
    }
    while ($true) {
        $password = Read-Host 'Yeni Wi-Fi şifresi [Şifresiz ağ için yalnızca Enter]' -AsSecureString
        if ($null -eq $password) { $password = New-Object Security.SecureString }
        if (Test-YoklamaPassword $password) {
            $password.MakeReadOnly()
            return @{ Ssid=$name; Password=$password }
        }
        $password.Dispose()
        Write-Host 'Şifreyi boş bırakın veya 8-63 yazdırılabilir ASCII karakteri kullanın.'
    }
}
function Read-YoklamaFailureAction {
    while ($true) {
        Write-Host ''
        Write-Host '1 - Geçerli arama ayarlarıyla yeniden dene'
        Write-Host '2 - Arama ayarlarını değiştir (Wi-Fi adı ve şifresi)'
        Write-Host '0 - Çıkış'
        $choice = Read-Host 'Seçiminiz (1, 2 veya 0)'
        switch ($choice) {
            '1' { return 'retry' }
            '2' { return 'edit' }
            '0' { return 'exit' }
            default { Write-Host 'Lütfen 1, 2 veya 0 seçin.' }
        }
    }
}
function Invoke-YoklamaTemporaryConnection {
    param($Client, [Guid]$AdapterId, [string]$TargetSsid, [Security.SecureString]$Password)
    if (-not (Test-YoklamaPassword $Password)) { throw 'Wi-Fi şifresi geçersiz. Arama ayarlarını değiştirip yeniden deneyin.' }
    $pointer = [IntPtr]::Zero
    $plain = $null
    try {
        if ($Password.Length -eq 0) { $plain = [String]::Empty }
        else {
            $pointer = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($Password)
            $plain = [Runtime.InteropServices.Marshal]::PtrToStringBSTR($pointer)
        }
        # XML ve düz metin şifre yalnızca bellekte kısa süreliğine bulunur; asla dosyada,
        # kayıtlı Windows profilinde, komut satırında veya konsol çıktısında yer almaz.
        return $Client.ConnectTemporary($AdapterId, $TargetSsid, $plain)
    } finally {
        $plain = $null
        if ($pointer -ne [IntPtr]::Zero) { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($pointer) }
    }
}
function Invoke-YoklamaAttempt {
    param([string]$TargetSsid, [bool]$UseEdited, [Security.SecureString]$Password)
    $client = $null
    try {
        Write-Host ('Aranıyor / bağlanılıyor: ' + $TargetSsid)
        if (-not $UseEdited -and (Test-YoklamaReady $TargetSsid)) { return $true }
        $client = New-Object YoklamaWifi
        $adapters = @($client.GetAdapters())
        if ($adapters.Length -eq 0) { throw 'Etkin Wi-Fi bağdaştırıcısı bulunamadı. Wi-Fi bağlantısını açıp yeniden deneyin.' }
        if ($UseEdited) {
            # Bu açık bir kullanıcı seçimidir. Boş girilen şifre, eski bir korumalı
            # profil olsa bile açık ağ anlamına gelir; eski profili değiştirme.
            foreach ($adapter in $adapters) {
                Write-Host 'Bu oturumda girdiğiniz ağ adı ve şifre deneniyor...'
                $result = Invoke-YoklamaTemporaryConnection $client $adapter.Id $TargetSsid $Password
                if ($result -eq 0 -and (Wait-YoklamaReady 20 $TargetSsid)) { return $true }
            }
            return $false
        }
        # İlk başlatmada mevcut kayıtlı kimlik bilgilerini koru ve kayıtlı korumalı
        # bir ağı sessizce açık bağlantıya düşürme.
        $savedPlans = @()
        $temporaryPlans = @()
        $profilesIncomplete = $false
        foreach ($adapter in $adapters) {
            try { $profiles = @($client.FindSavedProfiles($adapter.Id, $TargetSsid)) }
            catch { $profilesIncomplete = $true; continue }
            foreach ($profile in $profiles) { $savedPlans += @{ Adapter=$adapter.Id; Profile=$profile; Temporary=$false } }
            if ($profiles.Length -eq 0) { $temporaryPlans += @{ Adapter=$adapter.Id; Profile=''; Temporary=$true } }
        }
        $ordered = @(Select-YoklamaPlans $savedPlans $temporaryPlans ($profilesIncomplete -or $client.ProfileReadIncomplete))
        foreach ($plan in $ordered) {
            if ($plan.Temporary) {
                Write-Host 'Varsayılan şifresiz ağa bağlanılıyor...'
                $result = $client.ConnectOpenTemporary($plan.Adapter, $TargetSsid)
            } else {
                Write-Host 'Kayıtlı Wi-Fi ayarlarıyla bağlantı kuruluyor...'
                $result = $client.ConnectSaved($plan.Adapter, $TargetSsid, $plan.Profile)
            }
            if ($result -eq 0 -and (Wait-YoklamaReady 20 $TargetSsid)) { return $true }
        }
        return $false
    } finally {
        if ($null -ne $client) { $client.Dispose() }
    }
}
function Start-YoklamaLauncher {
    $target = $Ssid
    $useEdited = $false
    $password = $null
    try {
        Write-Host 'Yoklama Sistemi - Wi-Fi bağlantısı ve web arayüzü'
        while ($true) {
            $connected = $false
            try { $connected = Invoke-YoklamaAttempt $target $useEdited $password }
            catch { Write-Host ('Bağlantı tamamlanamadı: ' + $_.Exception.GetBaseException().Message) }
            if ($connected) { Open-Yoklama; return }
            Write-Host ('"' + $target + '" ağına bağlanılamadı veya yoklama cihazına erişilemedi.')
            $action = Read-YoklamaFailureAction
            if ($action -eq 'exit') { return }
            if ($action -eq 'edit') {
                $settings = Read-YoklamaSettings $target
                if ($null -ne $password) { $password.Dispose() }
                $target = $settings.Ssid
                $password = $settings.Password
                $useEdited = $true
            }
            # Yeniden deneme, değerleri tekrar istemeden en son girilen değerleri kullanır.
        }
    } finally {
        if ($null -ne $password) { $password.Dispose(); $password = $null }
    }
}
function Test-Launcher {
    # Yalnızca saf doğrulama: asla WLAN tanıtıcısı açmaz, bağlantı değiştirmez,
    # cihazla iletişim kurmaz, Ayarları açmaz veya tarayıcı başlatmaz.
    $xml = [YoklamaWifi]::OpenProfileXml($Ssid)
    if (-not [YoklamaWifi]::ProfileMatchesSsid($xml, $Ssid)) { throw 'Şifresiz profil doğrulanamadı.' }
    if ([YoklamaWifi]::ProfileMatchesSsid($xml, 'Wrong network')) { throw 'Ağ adı eşleştirmesi başarısız.' }
    $renamed = $xml.Replace('Yoklama geçici bağlantı', 'A differently named saved profile')
    if (-not [YoklamaWifi]::ProfileMatchesSsid($renamed, $Ssid)) { throw 'Profil adı doğrulanamadı.' }
    $multiple = $xml.Replace('<SSIDConfig>', '<SSIDConfig><SSID><name>Different network</name></SSID>')
    if (-not [YoklamaWifi]::ProfileMatchesSsid($multiple, $Ssid)) { throw 'Birden çok ağ adı içeren profil doğrulanamadı.' }
    if ([YoklamaWifi]::ProfileMatchesSsid($xml, 'yoklama Sistemi')) { throw 'Ağ adı karşılaştırması büyük/küçük harfe duyarlı olmalıdır.' }
    $protectedXml = [YoklamaWifi]::TemporaryProfileXml('Test & SSID', 'Test & "Key99')
    if (-not $protectedXml.Contains('<authentication>WPA2PSK</authentication>') -or -not $protectedXml.Contains('<encryption>AES</encryption>')) { throw 'Şifreli geçici profil doğrulanamadı.' }
    if (-not $protectedXml.Contains('&amp;') -or -not $protectedXml.Contains('&quot;')) { throw 'Ağ bilgilerinin XML kodlaması başarısız.' }
    if ([YoklamaWifi]::IsValidPassword('short')) { throw 'Kısa Wi-Fi şifresi hatalı olarak kabul edildi.' }
    $emptyPassword = New-Object Security.SecureString
    try { if (-not (Test-YoklamaPassword $emptyPassword)) { throw 'Boş şifre, şifresiz ağı seçmelidir.' } }
    finally { $emptyPassword.Dispose() }
    if (-not (Test-YoklamaResponse 'application/json; charset=utf-8' '{"ok":true,"adminExists":false,"rc522Version":"0x92","rfidCardReadCount":0,"attendanceActive":false}')) { throw 'Cihaz doğrulaması başarısız.' }
    if (Test-YoklamaResponse 'text/html' '<html>router</html>') { throw 'Farklı bir yönlendirici hatalı olarak kabul edildi.' }
    if (Test-YoklamaResponse 'application/json' '{"ok":true}') { throw 'Eksik yanıt hatalı olarak kabul edildi.' }
    $saved = @(@{Temporary=$false;Profile='Saved'})
    $temporary = @(@{Temporary=$true;Profile=''})
    $selected = @(Select-YoklamaPlans $saved $temporary $false)
    if ($selected.Length -ne 1 -or $selected[0].Temporary) { throw 'Kayıtlı profil önceliği başarısız.' }
    $selected = @(Select-YoklamaPlans @() $temporary $true)
    if ($selected.Length -ne 0) { throw 'Okunamayan profiller şifresiz bağlantıya izin vermemelidir.' }
    $selected = @(Select-YoklamaPlans @() $temporary $false)
    if ($selected.Length -ne 1 -or -not $selected[0].Temporary) { throw 'Şifresiz bağlantı seçimi başarısız.' }
    Write-Host 'PASS: PowerShell/C# derlemesi, ağ adı eşleştirmesi, kayıtlı profiller, geçici XML ve cihaz doğrulaması başarılı. Ağ bağlantıları değiştirilmedi.'
}

if ($env:YOKLAMA_LAUNCHER_ARGUMENT -eq '--self-test') {
    Test-Launcher
    exit 0
}

Start-YoklamaLauncher
exit 0
