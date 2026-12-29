"""Finds the tools of the Windows SDK (fxc.exe, dxc.exe), wherever it is installed.

Places, all looked at: WindowsSdkDir (set in a Visual Studio command prompt), the folder the SDK's installer wrote to
the registry, Program Files. The environment variable F4_WINDOWS_SDK names the folder by hand and is then the only
place, for example E:\\Windows Kits\\10 (the folder that holds bin, Include and Lib). The newest version found is taken.
devtools\\find_sdk.ps1 does the same for the PowerShell scripts.
"""
import functools
import glob
import os
import winreg


def roots():
    if os.environ.get("F4_WINDOWS_SDK"):
        return [os.environ["F4_WINDOWS_SDK"].rstrip("\\/")]
    found = [os.environ.get("WindowsSdkDir")]
    for key in (r"SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots", r"SOFTWARE\Microsoft\Windows Kits\Installed Roots"):
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key) as handle:
                found.append(winreg.QueryValueEx(handle, "KitsRoot10")[0])
        except OSError:
            pass
    for name, usual in (("ProgramFiles(x86)", r"C:\Program Files (x86)"), ("ProgramFiles", r"C:\Program Files")):
        found.append(os.path.join(os.environ.get(name, usual), "Windows Kits", "10"))
    return list(dict.fromkeys(root.rstrip("\\/") for root in found if root))


def version(path):
    name = os.path.basename(os.path.dirname(os.path.dirname(path)))
    return [int(part) if part.isdigit() else 0 for part in name.split(".")]


@functools.lru_cache(None)
def sdk_tool(name):
    found = [path for root in roots() for path in glob.glob(os.path.join(glob.escape(root), "bin", "*", "x64", name))]
    if not found:
        raise SystemExit("%s not found. Looked for bin\\<version>\\x64\\%s under: %s. Install the Windows 10/11 SDK, or name its "
                         "folder in the environment variable F4_WINDOWS_SDK, for example E:\\Windows Kits\\10" % (name, name, "; ".join(roots())))
    return max(found, key=version)
