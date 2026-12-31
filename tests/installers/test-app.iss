; The runner tests' made-up apps, built by CI: iscc /DApp=… /DVersion=… /DPrivileges=lowest|admin /DOverride=1|0 /DSleep=ms /DOut=…
[Setup]
AppId=IceSuite.{#App}
AppName={#App}
AppVersion={#Version}
DefaultDirName={autopf}\{#App}
DisableProgramGroupPage=yes
PrivilegesRequired={#Privileges}
#if Override == "1"
PrivilegesRequiredOverridesAllowed=commandline dialog
#endif
CloseApplications=yes
OutputDir={#Out}
OutputBaseFilename={#Name}-{#Version}
[Files]
Source: "{#App1}"; DestDir: "{app}"; DestName: "app.exe"; Flags: ignoreversion
#if Sleep != "0"
[Code]
procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then Sleep({#Sleep});
end;
#endif
