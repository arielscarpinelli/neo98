#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Puts the files NeoXP's kernel starts with on a folder that is its drive C:.

    python tools/nt_disk.py --iso XP.iso [--disk build/xp-files/c]

They come from the user's own Windows XP disc and stay out of the repository.
"""
import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path

import nt_hive

ROOT = Path(__file__).resolve().parents[1]
DISK = ROOT / 'build/xp-files/c'
SYSTEM32 = ('NTDLL.DLL', 'C_1252.NLS', 'C_437.NLS', 'L_INTL.NLS', 'LOCALE.NLS', 'UNICODE.NLS', 'SORTKEY.NLS',
            'SORTTBLS.NLS', 'CTYPE.NLS', 'NTOSKRNL.EXE', 'WIN32K.SYS', 'SMSS.EXE', 'CSRSS.EXE', 'CSRSRV.DLL', 'BASESRV.DLL',
            'WINSRV.DLL', 'KERNEL32.DLL', 'USER32.DLL', 'GDI32.DLL', 'FRAMEBUF.DLL')
DRIVERS = ('DXG.SYS', 'DXGTHK.SYS')
# What programs with windows and CMD use, and the programs themselves.
PROGRAMS = ('ADVAPI32.DLL', 'RPCRT4.DLL', 'SECUR32.DLL', 'MSVCRT.DLL', 'COMCTL32.DLL', 'COMDLG32.DLL', 'SHELL32.DLL', 'SHLWAPI.DLL',
            'WINSPOOL.DRV', 'IMM32.DLL', 'LPK.DLL', 'USP10.DLL', 'VERSION.DLL', 'OLE32.DLL', 'OLEAUT32.DLL', 'UXTHEME.DLL',
            'MSCTF.DLL', 'SXS.DLL', 'APPHELP.DLL', 'WINMM.DLL', 'MSVCRT40.DLL', 'KBDUS.DLL', 'CONIME.EXE', 'CMD.EXE', 'NOTEPAD.EXE',
            'WINMINE.EXE', 'CALC.EXE', 'SOL.EXE', 'CARDS.DLL')
# Logon, services, themes and the shell.
LOGON = ('CTFMON.EXE', 'LOGONUI.EXE', 'LSASS.EXE', 'SERVICES.EXE', 'SVCHOST.EXE', 'USERINIT.EXE', 'WINLOGON.EXE',
         'ACTIVEDS.DLL', 'ACTXPRXY.DLL', 'ADSLDPC.DLL', 'ADVPACK.DLL', 'ASYCFILT.DLL', 'ATL.DLL', 'AUTHZ.DLL', 'BATMETER.DLL',
         'BROWSEUI.DLL', 'CABINET.DLL', 'CDFVIEW.DLL', 'CERTCLI.DLL', 'CFGMGR32.DLL', 'CLBCATQ.DLL', 'CLUSAPI.DLL',
         'COMPSTUI.DLL', 'COMRES.DLL', 'CREDUI.DLL', 'CRYPT32.DLL', 'CRYPTDLL.DLL', 'CRYPTNET.DLL', 'CRYPTSVC.DLL',
         'CRYPTUI.DLL', 'CSCDLL.DLL', 'CSCUI.DLL', 'D3DXOF.DLL', 'DBGHELP.DLL', 'DCIMAN32.DLL', 'DDRAW.DLL', 'DEVMGR.DLL',
         'DHCPCSVC.DLL', 'DINPUT.DLL', 'DNSAPI.DLL', 'DOT3API.DLL', 'DOT3DLG.DLL', 'DPCDLL.DLL', 'DRMCLIEN.DLL', 'DRPROV.DLL',
         'DSSENH.DLL', 'DUSER.DLL', 'EAPPCFG.DLL', 'EAPPPRXY.DLL', 'EFSADU.DLL', 'ESENT.DLL', 'ESENT97.DLL', 'EVENTCLS.DLL',
         'EVENTLOG.DLL', 'GLU32.DLL', 'HLINK.DLL', 'HNETCFG.DLL', 'HTTPAPI.DLL', 'ICMP.DLL', 'IMAGEHLP.DLL', 'IMGUTIL.DLL',
         'INETCOMM.DLL', 'INETCPLC.DLL', 'INPUT.DLL', 'INSENG.DLL', 'IPHLPAPI.DLL', 'IPSECSVC.DLL', 'KERBEROS.DLL',
         'KEYMGR.DLL', 'LICDLL.DLL', 'LINKINFO.DLL', 'LSASRV.DLL', 'LZ32.DLL', 'MCIOLE16.DLL', 'MFC42.DLL', 'MFC42U.DLL',
         'MLANG.DLL', 'MOBSYNC.DLL', 'MPR.DLL', 'MPRAPI.DLL', 'MPRMSG.DLL', 'MPRUI.DLL', 'MSACM32.DLL', 'MSAPSSPC.DLL',
         'MSASN1.DLL', 'MSDMO.DLL', 'MSGINA.DLL', 'MSHTML.DLL', 'MSIMG32.DLL', 'MSIMTF.DLL', 'MSLS31.DLL', 'MSNSSPC.DLL',
         'MSOERT2.DLL', 'MSPRIVS.DLL', 'MSRATELC.DLL', 'MSRATING.DLL', 'MSSIGN32.DLL', 'MSUTB.DLL', 'MSV1_0.DLL',
         'MSVCP60.DLL', 'MSVFW32.DLL', 'MSWSOCK.DLL', 'MTXDM.DLL', 'MYDOCS.DLL', 'NCOBJAPI.DLL', 'NDDEAPI.DLL', 'NETAPI32.DLL',
         'NETCFGX.DLL', 'NETEVENT.DLL', 'NETLOGON.DLL', 'NETMAN.DLL', 'NETMSG.DLL', 'NETPLWIZ.DLL', 'NETRAP.DLL',
         'NETSHELL.DLL', 'NETUI0.DLL', 'NETUI1.DLL', 'NETUI2.DLL', 'NTDSAPI.DLL', 'NTLANMAN.DLL', 'NTLSAPI.DLL', 'NTMARTA.DLL',
         'NTSHRUI.DLL', 'OAKLEY.DLL', 'OCCACHE.DLL', 'OCMANAGE.DLL', 'ODBC32.DLL', 'ODBCCP32.DLL', 'ODBCCR32.DLL',
         'ODBCCU32.DLL', 'ODBCINT.DLL', 'OLEACC.DLL', 'OLEACCRC.DLL', 'ONEX.DLL', 'OPENGL32.DLL', 'PAUTOENR.DLL', 'PIDGEN.DLL',
         'POWRPROF.DLL', 'PRINTUI.DLL', 'PROFMAP.DLL', 'PSAPI.DLL', 'PSBASE.DLL', 'PSTOREC.DLL', 'PSTORSVC.DLL', 'QUERY.DLL',
         'RASADHLP.DLL', 'RASAPI32.DLL', 'RASDLG.DLL', 'RASMAN.DLL', 'RASMANS.DLL', 'REGAPI.DLL', 'RICHED20.DLL',
         'RICHED32.DLL', 'RPCSS.DLL', 'RSAENH.DLL', 'RTUTILS.DLL', 'SAMLIB.DLL', 'SAMSRV.DLL', 'SCECLI.DLL', 'SCESRV.DLL',
         'SCHANNEL.DLL', 'SCLGNTFY.DLL', 'SECURITY.DLL', 'SENS.DLL', 'SENSAPI.DLL', 'SERIALUI.DLL', 'SETUPAPI.DLL', 'SFC.DLL',
         'SFCFILES.DLL', 'SFC_OS.DLL', 'SHDOCVW.DLL', 'SHFOLDER.DLL', 'SHGINA.DLL', 'SHIMENG.DLL', 'SHSVCS.DLL', 'SPTIP.DLL',
         'STI.DLL', 'STOBJECT.DLL', 'STRMFILT.DLL', 'SYSSETUP.DLL', 'TAPI32.DLL', 'THEMEUI.DLL', 'TSAPPCMP.DLL',
         'TWAIN_32.DLL', 'UMPNPMGR.DLL', 'URL.DLL', 'URLMON.DLL', 'USERENV.DLL', 'UTILDLL.DLL', 'VDMDBG.DLL', 'W32TIME.DLL',
         'W32TOPL.DLL', 'W3SSL.DLL', 'WDIGEST.DLL', 'WEBCHECK.DLL', 'WINHTTP.DLL', 'WININET.DLL', 'WINIPSEC.DLL', 'WINRNR.DLL',
         'WINSCARD.DLL', 'WINSTA.DLL', 'WINTRUST.DLL', 'WLDAP32.DLL', 'WLNOTIFY.DLL', 'WMASF.DLL', 'WMI.DLL', 'WMIDX.DLL',
         'WMVCORE.DLL', 'WPA.DBL', 'WS2HELP.DLL', 'WS2_32.DLL', 'WSHTCPIP.DLL', 'WSOCK32.DLL', 'WTSAPI32.DLL', 'WZCDLG.DLL',
         'XENROLL.DLL', 'XPSP1RES.DLL', 'XPSP2RES.DLL', 'XPSP3RES.DLL')
ELSEWHERE = {'EXPLORER.EXE': 'explorer.exe', 'LUNA.THEME': 'Resources/Themes/Luna.theme', 'LUNA.MSSTYLES': 'Resources/Themes/Luna/Luna.msstyles'}
FONTS = ('VGASYS.FON', 'VGAFIX.FON', 'VGAOEM.FON', 'SSERIFE.FON', 'SERIFE.FON', 'COURE.FON', 'SMALLE.FON', 'DOSAPP.FON', 'MARLETT.TTF',
         'MICROSS.TTF', 'TAHOMA.TTF', 'TAHOMABD.TTF', 'ARIAL.TTF', 'ARIALBD.TTF', 'COUR.TTF', 'LUCON.TTF', 'TIMES.TTF', 'SYMBOL.TTF')

# Side by side assemblies: folder on the disc, files, name and version. The
# last part of a name is a hash over the rest, as CSRSS looks for it.
CONTROLS = '6595b64144ccf1df_6.0.2600.5512_x-ww_35d4ce83'
GDIPLUS = '6595b64144ccf1df_1.0.2600.5512_x-ww_dfb54e0c'
ASSEMBLIES = {
    'I386/ASMS/1/DEFAULT/DEFAULT.MAN':
        'Manifests/x86_Microsoft.Windows.SystemCompatible_6595b64144ccf1df_5.1.2600.2000_x-ww_bcc9a281.Manifest',
    'I386/ASMS/2/DEFAULT/DEFAULT.MAN':
        'Policies/x86_policy.5.1.Microsoft.Windows.SystemCompatible_6595b64144ccf1df_x-ww_a0111510/5.1.2600.2000.Policy',
    'I386/ASMS/10/MSFT/WINDOWS/GDIPLUS/GDIPLUS.MAN': f'Manifests/x86_Microsoft.Windows.GdiPlus_{GDIPLUS}.Manifest',
    'I386/ASMS/10/MSFT/WINDOWS/GDIPLUS/GDIPLUS.DL_': f'x86_Microsoft.Windows.GdiPlus_{GDIPLUS}/GdiPlus.dll',
    'I386/ASMS/10/POLICY/MSFT/WINDOWS/GDIPLUS/GDIPLUS.MAN':
        'Policies/x86_policy.1.0.Microsoft.Windows.GdiPlus_6595b64144ccf1df_x-ww_4e8510ac/1.0.2600.5512.Policy',
    'I386/ASMS/60/MSFT/WINDOWS/COMMON/CONTROLS/CONTROLS.MAN': f'Manifests/x86_Microsoft.Windows.Common-Controls_{CONTROLS}.Manifest',
    'I386/ASMS/60/MSFT/WINDOWS/COMMON/CONTROLS/COMCTL32.DL_': f'x86_Microsoft.Windows.Common-Controls_{CONTROLS}/comctl32.dll',
    'I386/ASMS/60/POLICY/60/COMCTL/COMCTL.MAN':
        'Policies/x86_policy.6.0.Microsoft.Windows.Common-Controls_6595b64144ccf1df_x-ww_5ddad775/6.0.2600.5512.Policy'}


PROFILES = 'Documents and Settings'
# What Setup puts into the folders each new user gets a copy of, and into those of everybody.
FOLDERS = {
    'Default User': ('Application Data/Microsoft', 'Cookies', 'Desktop', 'Favorites', 'Local Settings/Application Data', 'Local Settings/History',
                     'Local Settings/Temp', 'Local Settings/Temporary Internet Files', 'My Documents', 'NetHood', 'PrintHood', 'Recent', 'SendTo',
                     'Start Menu/Programs/Startup', 'Templates'),
    'All Users': ('Application Data/Microsoft', 'Desktop', 'Documents', 'Favorites', 'Start Menu/Programs/Startup', 'Templates')}


def unpack(archive, names, folder):
    tool = shutil.which('7z') or shutil.which('7zz')
    if not tool:
        raise SystemExit('7z is missing')
    subprocess.run([tool, 'e', '-y', f'-o{folder}', str(archive), *names], capture_output=True)
    return {path.name.upper(): path for path in Path(folder).glob('*')} if Path(folder).exists() else {}


def packed(name):
    """The name of a packed file on the disc: LUNA.MS_ for LUNA.MSSTYLES."""
    stem, _, kind = name.rpartition('.')
    return f'{stem}.{kind[:2]}_'


def linked(disk, folder, replace):
    """The same disk through links in a folder, with other files (or none) for names of system32."""
    folder = Path(folder)
    for path in disk.iterdir():
        if path.name == PROFILES:
            shutil.copytree(path, folder / path.name)    # its own, as the registry below
        elif path.name.upper() != 'WINDOWS':
            (folder / path.name).symlink_to(path.resolve())
    for place in ('WINDOWS', 'WINDOWS/system32'):
        (folder / place).mkdir()
        for path in (disk / place).iterdir():
            if path.name.lower() != 'system32' and path.name.lower() not in replace:
                (folder / place / path.name).symlink_to(path.resolve())
    for name, file in replace.items():
        if file:
            (folder / 'WINDOWS/system32' / name).symlink_to(Path(file).resolve())
    # The registry is its own, so that what a run keeps stays here.
    (folder / 'WINDOWS/system32/config').unlink()
    shutil.copytree(disk / 'WINDOWS/system32/config', folder / 'WINDOWS/system32/config')
    return folder


def fill(iso, disk=DISK):
    """Copies what is not there yet; returns the names the disc does not have."""
    system = disk / 'WINDOWS/system32'
    system.mkdir(parents=True, exist_ok=True)
    (disk / 'WINDOWS/TEMP').mkdir(exist_ok=True)
    (system / 'drivers').mkdir(exist_ok=True)
    (disk / 'WINDOWS/Fonts').mkdir(exist_ok=True)
    places = {name: system / name.lower() for name in SYSTEM32} | {name: system / 'drivers' / name.lower() for name in DRIVERS}
    places |= {name: system / name.lower() for name in PROGRAMS} | {name: disk / 'WINDOWS/Fonts' / name.lower() for name in FONTS}
    places |= {name: system / name.lower() for name in LOGON} | {name: disk / 'WINDOWS' / place for name, place in ELSEWHERE.items()}
    wanted = [name for name, place in places.items() if not place.exists()]
    registry = system / 'config/neoxp.registry'
    if not registry.exists():
        with tempfile.TemporaryDirectory() as temporary:
            files = unpack(iso, ['I386/' + name for name in nt_hive.FILES], temporary)
            nt_hive.make({name: files[name].read_bytes() for name in nt_hive.FILES}, registry)
    for user, folders in FOLDERS.items():
        for name in folders:
            (disk / PROFILES / user / name).mkdir(parents=True, exist_ok=True)
    default = disk / PROFILES / 'Default User/NTUSER.DAT'
    if not default.exists():
        nt_hive.part(registry, r'\REGISTRY\USER\.DEFAULT', default)
    missing = []
    for source, target in ASSEMBLIES.items():
        place = disk / 'WINDOWS/WinSxS' / target
        if not place.exists():
            place.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory() as temporary:
                file = next(iter(unpack(iso, [source], Path(temporary) / 'disc').values()), None)
                if file and source.endswith('_'):
                    file = next(iter(unpack(file, [], Path(temporary) / 'file').values()), None)
                if file:
                    shutil.copyfile(file, place)
                else:
                    missing.append(source)
    if not wanted:
        return missing
    with tempfile.TemporaryDirectory() as temporary:
        names = [folder + name for file in wanted for folder in ('I386/', 'I386/SYSTEM32/') for name in (file, packed(file))]
        files = unpack(iso, names, Path(temporary) / 'disc')
        for name in wanted:
            # I386/SYSTEM32 has the SMSS.EXE of text mode setup; the one of
            # Windows is the packed file.
            source = files.get(name)
            if packed(name) in files:
                source = next(iter(unpack(files[packed(name)], [], Path(temporary) / name).values()), None)
            if source:
                places[name].parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, places[name])
            else:
                missing.append(name)
    return missing


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--iso', type=Path, required=True)
    parser.add_argument('--disk', type=Path, default=DISK)
    options = parser.parse_args()
    if not options.iso.is_file():
        raise SystemExit(f'{options.iso} is missing')
    missing = fill(options.iso, options.disk)
    if missing:
        raise SystemExit('Not found on the disc: ' + ', '.join(missing))
    print(f'{options.disk}: ready')


if __name__ == '__main__':
    main()
