; Texts of the setup, English and German. Included by OpenW3D.iss (UTF-8 with BOM).
; %n is a line break, %1, %2 ... are filled in by the script.

[Messages]
en.WelcomeLabel2=This sets up OpenW3D Renegade {#AppVer}, a modernised engine for Command & Conquer Renegade, or updates it.%n%nOpenW3D is a modified version of the C&C Renegade source code, not made or endorsed by Electronic Arts. It is free software under the GNU GPL v3; source code: {#SourceURL}%n%nYou need your own installation of C&C Renegade (the Steam version 1.037 is recommended). Setup copies the game data from it into a new folder and leaves the original installation unchanged.%n%nIf you like, Setup makes HD textures from that data on your PC (takes a while, needs a Vulkan graphics card).
de.WelcomeLabel2=Hiermit installieren oder aktualisieren Sie OpenW3D Renegade {#AppVer}, eine modernisierte Engine für Command & Conquer Renegade.%n%nOpenW3D ist eine veränderte Version des Quellcodes von C&C Renegade und wurde nicht von Electronic Arts erstellt oder unterstützt. Es ist freie Software unter der GNU GPL v3; Quellcode: {#SourceURL}%n%nSie brauchen eine eigene Installation von C&C Renegade (empfohlen: Steam-Version 1.037). Das Setup kopiert die Spieldaten daraus in einen neuen Ordner und lässt das Original unverändert.%n%nAuf Wunsch erzeugt das Setup daraus HD-Texturen auf Ihrem PC (dauert eine Weile, braucht eine Vulkan-Grafikkarte).

en.ConfirmUninstall=Do you want to remove %1 from this PC?%n%nIn the next step you can choose whether to keep your savegames and settings.
de.ConfirmUninstall=Möchten Sie %1 von diesem PC entfernen?%n%nIm nächsten Schritt können Sie wählen, ob Ihre Spielstände und Einstellungen behalten werden.

[CustomMessages]
en.StartGame=Start OpenW3D Renegade
de.StartGame=OpenW3D Renegade starten

; --- update or new installation ---
en.ModeTitle=OpenW3D Renegade is already installed
de.ModeTitle=OpenW3D Renegade ist schon installiert
en.ModeDesc=Do you want to update it or install into a new folder?
de.ModeDesc=Möchten Sie es aktualisieren oder in einen neuen Ordner installieren?
en.ModeUpdate=Update this installation
de.ModeUpdate=Diese Installation aktualisieren
en.ModeRepair=Repair this installation
de.ModeRepair=Diese Installation reparieren
en.ModeDowngrade=Replace this installation with the older version {#AppVer}
de.ModeDowngrade=Diese Installation durch die ältere Version {#AppVer} ersetzen
en.ModeVersions=Installed: version %1. This setup: version {#AppVer}.
de.ModeVersions=Installiert: Version %1. Dieses Setup: Version {#AppVer}.
en.ModeUpdateInfo=Only the program files are replaced. Your settings, key bindings, savegames, screenshots and own files stay as they are, and so do the copied Renegade files and the HD textures.
de.ModeUpdateInfo=Nur die Programmdateien werden ersetzt. Ihre Einstellungen, Tastenbelegung, Spielstände, Screenshots und eigenen Dateien bleiben erhalten, ebenso die kopierten Renegade-Dateien und die HD-Texturen.
en.ModeOther=&Other folder...
de.ModeOther=&Anderer Ordner...
en.ModeOtherPrompt=Select the folder of the installation you want to update.
de.ModeOtherPrompt=Wählen Sie den Ordner der Installation, die Sie aktualisieren möchten.
en.ModeNew=Install into a new folder
de.ModeNew=In einen neuen Ordner installieren
en.ModeNewInfo=Copies the game data from your Renegade installation again. The installation above stays as it is.
de.ModeNewInfo=Die Spieldaten werden noch einmal aus Ihrer Renegade-Installation kopiert. Die Installation oben bleibt, wie sie ist.
en.NotOurs=There is no OpenW3D Renegade made by this setup in this folder:%n%1
de.NotOurs=In diesem Ordner ist kein OpenW3D Renegade, das mit diesem Setup eingerichtet wurde:%n%1
en.AskUpdate=OpenW3D Renegade %1 is already installed in this folder.%n%nUpdate it to version {#AppVer}? Settings, savegames and your own files are kept.
de.AskUpdate=In diesem Ordner ist schon OpenW3D Renegade %1 installiert.%n%nMöchten Sie es auf Version {#AppVer} aktualisieren? Einstellungen, Spielstände und eigene Dateien bleiben erhalten.
en.AskDowngrade=The installed version %1 is newer than this setup ({#AppVer}).%n%nThe older version may not read newer settings and savegames correctly. Do you really want to go back to it?
de.AskDowngrade=Die installierte Version %1 ist neuer als dieses Setup ({#AppVer}).%n%nDie ältere Version kann neuere Einstellungen und Spielstände möglicherweise nicht richtig lesen. Möchten Sie wirklich zu ihr zurückkehren?
en.GameRunning=OpenW3D Renegade is running or its files are in use:%n%1%n%nPlease close the game, then click Retry.
de.GameRunning=OpenW3D Renegade läuft noch oder seine Dateien werden benutzt:%n%1%n%nBitte beenden Sie das Spiel und klicken Sie dann auf Wiederholen.
en.GameRunningErr=OpenW3D Renegade is running. Close the game and start Setup again. Nothing was changed.
de.GameRunningErr=OpenW3D Renegade läuft noch. Beenden Sie das Spiel und starten Sie das Setup erneut. Es wurde nichts verändert.
en.BackupErr=This file could not be replaced:%n%1%n%nNothing was changed. Close programs that may use it and try again.
de.BackupErr=Diese Datei konnte nicht ersetzt werden:%n%1%n%nEs wurde nichts verändert. Schließen Sie Programme, die sie benutzen könnten, und versuchen Sie es erneut.
en.RestoreErr=The update was stopped and some program files could not be put back. Your settings and savegames are not affected.%n%nPlease run this setup again and choose the update.
de.RestoreErr=Die Aktualisierung wurde abgebrochen und einige Programmdateien konnten nicht zurückgelegt werden. Ihre Einstellungen und Spielstände sind davon nicht betroffen.%n%nBitte starten Sie dieses Setup noch einmal und wählen Sie die Aktualisierung.

; --- Renegade installation ---
en.SrcTitle=Your C&C Renegade installation
de.SrcTitle=Ihre Installation von C&C Renegade
en.SrcDesc=Where is Command & Conquer Renegade installed?
de.SrcDesc=Wo ist Command & Conquer Renegade installiert?
en.SrcText=Setup copies the game data from this folder. The folder itself is only read and never changed.%n%nSelect the folder that contains Data\always.dat, then click Next.
de.SrcText=Das Setup kopiert die Spieldaten aus diesem Ordner. Der Ordner selbst wird nur gelesen und nie verändert.%n%nWählen Sie den Ordner, der Data\always.dat enthält, und klicken Sie auf Weiter.
en.SrcFound=Installations found on this PC:
de.SrcFound=Auf diesem PC gefundene Installationen:
en.SrcNone=(none found, use Browse)
de.SrcNone=(keine gefunden, bitte Durchsuchen benutzen)
en.SrcNoFolder=The folder does not exist.
de.SrcNoFolder=Der Ordner existiert nicht.
en.SrcIncomplete=This does not look like a complete C&C Renegade installation. Missing in the Data folder:%1
de.SrcIncomplete=Das scheint keine vollständige Installation von C&C Renegade zu sein. Im Ordner Data fehlt:%1
en.SrcIsOurs=This folder is an OpenW3D installation. Choose the original C&C Renegade installation.
de.SrcIsOurs=Dieser Ordner ist eine OpenW3D-Installation. Wählen Sie die originale Installation von C&C Renegade.
en.SrcOtherVersion=This Renegade installation is not the version OpenW3D was tested with (Steam version 1.037).%n%nOpenW3D may still work with it. Continue?
de.SrcOtherVersion=Diese Renegade-Installation ist nicht die Version, mit der OpenW3D getestet wurde (Steam-Version 1.037).%n%nOpenW3D kann trotzdem damit funktionieren. Fortfahren?
en.SrcErr=C&C Renegade installation "%1": %2
de.SrcErr=Installation von C&C Renegade "%1": %2

; --- target folder ---
en.DirSpace=Disk space needed: %1 MB, with HD textures %2 MB.
de.DirSpace=Benötigter Speicherplatz: %1 MB, mit HD-Texturen %2 MB.
en.DirInSource=The new folder must not be your Renegade installation, a folder inside it or a folder containing it.
de.DirInSource=Der neue Ordner darf nicht Ihre Renegade-Installation sein, nicht darin liegen und sie nicht enthalten.
en.DirNotEmpty=The folder %1 already exists and is not empty. Choose a new folder.
de.DirNotEmpty=Der Ordner %1 existiert schon und ist nicht leer. Wählen Sie einen neuen Ordner.
en.NoSpace=Not enough free disk space: %1 MB needed, %2 MB free.
de.NoSpace=Nicht genug freier Speicherplatz: %1 MB werden gebraucht, %2 MB sind frei.
en.AskNoSpaceHD=There is not enough free space for the HD textures (%1 MB needed with them, %2 MB free).%n%nContinue anyway? You can switch the HD textures off on the next page.
de.AskNoSpaceHD=Für die HD-Texturen ist nicht genug Speicherplatz frei (mit ihnen werden %1 MB gebraucht, %2 MB sind frei).%n%nTrotzdem fortfahren? Auf der nächsten Seite können Sie die HD-Texturen abwählen.
en.NoSpaceHD=Not enough free disk space for the HD textures: %1 MB needed, %2 MB free. Untick the HD option or free some space.
de.NoSpaceHD=Nicht genug freier Speicherplatz für die HD-Texturen: %1 MB werden gebraucht, %2 MB sind frei. Wählen Sie die HD-Texturen ab oder schaffen Sie Platz.

; --- options ---
en.TaskHD=Generate HD textures (takes a while, needs a Vulkan graphics card)
de.TaskHD=HD-Texturen erzeugen (dauert eine Weile, braucht eine Vulkan-Grafikkarte)
en.TaskDlss=NVIDIA DLSS (downloaded from NVIDIA, NVIDIA licence)
de.TaskDlss=NVIDIA DLSS (Download von NVIDIA, Lizenz von NVIDIA)
en.TaskFsr=AMD FSR (downloaded from AMD, AMD licence)
de.TaskFsr=AMD FSR (Download von AMD, Lizenz von AMD)
en.TaskIcon=Create a desktop shortcut
de.TaskIcon=Verknüpfung auf dem Desktop anlegen
en.StHDKept=HD textures: up to date, they are kept.
de.StHDKept=HD-Texturen: aktuell, sie bleiben erhalten.
en.StHDRepair=HD textures: they are kept. Black patches on some of them are repaired (a few seconds).
de.StHDRepair=HD-Texturen: Sie bleiben erhalten. Schwarze Flecken auf einigen werden behoben (wenige Sekunden).
en.StHDOld=HD textures: this version makes better ones. The old ones are kept until the new ones are finished.
de.StHDOld=HD-Texturen: Diese Version erzeugt bessere. Die alten bleiben, bis die neuen fertig sind.
en.StHDPart=HD textures: %1 of %2 files are missing.
de.StHDPart=HD-Texturen: %1 von %2 Dateien fehlen.
en.StVendorKept=%1: installed, it is kept.
de.StVendorKept=%1: installiert, es bleibt erhalten.
en.StVendorOther=%1: another version is installed. It is kept unless you tick the download.
de.StVendorOther=%1: Eine andere Version ist installiert. Sie bleibt, wenn Sie den Download nicht ankreuzen.

; --- licences and downloads ---
en.LicTitle=%1 licence
de.LicTitle=Lizenz für %1
en.LicDesc=%1 is not part of OpenW3D. Setup downloads it from %2 under %2's licence.
de.LicDesc=%1 ist kein Teil von OpenW3D. Das Setup lädt es von %2 unter der Lizenz von %2 herunter.
en.LicText=Please read the licence. To download %1 you have to accept it; otherwise click Back and untick the option.
de.LicText=Bitte lesen Sie die Lizenz. Um %1 herunterzuladen, müssen Sie sie annehmen; andernfalls klicken Sie auf Zurück und wählen die Option ab.
en.LicAccept=I accept the %1 licence
de.LicAccept=Ich nehme die Lizenz von %1 an
en.LicNeeded=Please accept the licence, or click Back and untick the option.
de.LicNeeded=Bitte nehmen Sie die Lizenz an oder klicken Sie auf Zurück und wählen Sie die Option ab.
en.DlTitle=Downloading
de.DlTitle=Download
en.DlDesc=Downloading the optional files you chose from their vendors.
de.DlDesc=Die gewählten Zusatzdateien werden von ihren Herstellern heruntergeladen.
en.DlFile=Downloading %1
de.DlFile=%1 wird heruntergeladen
en.DlCopyErr=Could not copy %1.
de.DlCopyErr=%1 konnte nicht kopiert werden.
en.DlFailed=%1 could not be downloaded:%n%2%n%nThe game works without it and uses its own upscaler instead.
de.DlFailed=%1 konnte nicht heruntergeladen werden:%n%2%n%nDas Spiel funktioniert auch ohne und benutzt dann sein eigenes Upscaling.
en.DlFailedKept=%1 could not be downloaded:%n%2%n%nThe installed version is kept.
de.DlFailedKept=%1 konnte nicht heruntergeladen werden:%n%2%n%nDie installierte Version bleibt erhalten.

; --- HD textures ---
en.HDTitle=HD textures
de.HDTitle=HD-Texturen
en.HDDesc=Generating HD textures from your game data. This takes a while.
de.HDDesc=Aus Ihren Spieldaten werden HD-Texturen erzeugt. Das dauert eine Weile.
en.HDStart=Starting...
de.HDStart=Wird gestartet...
en.HDStep=Generating HD textures: %1
de.HDStep=HD-Texturen werden erzeugt: %1
en.HDCount=%1 of %2
de.HDCount=%1 von %2
en.HDRepairDesc=Repairing the existing HD textures. This takes a few seconds.
de.HDRepairDesc=Die vorhandenen HD-Texturen werden repariert. Das dauert wenige Sekunden.
en.HDRepairStep=Removing black patches at a distance
de.HDRepairStep=Schwarze Flecken in der Entfernung werden behoben
en.HDRepairFailed=Not all HD textures could be repaired:%n%1%n%nThe existing ones are kept and still work. Setup tries again at the next update. Details: %2
de.HDRepairFailed=Nicht alle HD-Texturen konnten repariert werden:%n%1%n%nDie vorhandenen bleiben erhalten und funktionieren weiter. Bei der nächsten Aktualisierung versucht es das Setup noch einmal. Einzelheiten: %2
en.HDFailed=The HD textures could not be generated:%n%1%n%nThe game works without them; the HD texture option has been switched off. Details: %2
de.HDFailed=Die HD-Texturen konnten nicht erzeugt werden:%n%1%n%nDas Spiel funktioniert auch ohne sie; die Option für HD-Texturen wurde ausgeschaltet. Einzelheiten: %2
en.HDFailedKept=The new HD textures could not be generated:%n%1%n%nThe old ones are kept. Details: %2
de.HDFailedKept=Die neuen HD-Texturen konnten nicht erzeugt werden:%n%1%n%nDie alten bleiben erhalten. Einzelheiten: %2

; --- summary page ---
en.MemoUpdate=Update:
de.MemoUpdate=Aktualisierung:
en.MemoVersions=Version %1 becomes version {#AppVer}
de.MemoVersions=Aus Version %1 wird Version {#AppVer}
en.MemoKept=Kept:
de.MemoKept=Bleibt erhalten:
en.MemoKeptList=Settings, key bindings, savegames, screenshots, your own files
de.MemoKeptList=Einstellungen, Tastenbelegung, Spielstände, Screenshots, eigene Dateien
en.MemoKeptGame=Copied Renegade files
de.MemoKeptGame=Kopierte Renegade-Dateien
en.MemoKeptHD=HD textures
de.MemoKeptHD=HD-Texturen
en.MemoSource=Game data copied from:
de.MemoSource=Spieldaten werden kopiert aus:

; --- uninstall ---
en.UnAskTitle=Keep your savegames and settings?
de.UnAskTitle=Spielstände und Einstellungen behalten?
en.UnAskText=They are in this folder:%n%1
de.UnAskText=Sie liegen in diesem Ordner:%n%1
en.UnKeep=&Keep them%nSavegames, settings, key bindings, screenshots and files you added stay in the folder. Everything else is removed.
de.UnKeep=&Behalten%nSpielstände, Einstellungen, Tastenbelegung, Screenshots und von Ihnen hinzugefügte Dateien bleiben im Ordner. Alles andere wird entfernt.
en.UnDelete=&Delete everything%nThe whole folder is deleted, with all savegames and all files in it. This cannot be undone.
de.UnDelete=&Alles löschen%nDer ganze Ordner wird gelöscht, mit allen Spielständen und allen Dateien darin. Das lässt sich nicht rückgängig machen.
en.UnRunning=OpenW3D Renegade is running:%n%1%n%nPlease close the game, then click Retry.
de.UnRunning=OpenW3D Renegade läuft noch:%n%1%n%nBitte beenden Sie das Spiel und klicken Sie dann auf Wiederholen.
en.KeptNote=OpenW3D Renegade was removed. This folder holds your savegames, settings and own files. To use them again, install OpenW3D Renegade into this folder. If you do not need them any more, delete the folder.
de.KeptNote=OpenW3D Renegade wurde entfernt. In diesem Ordner liegen Ihre Spielstände, Einstellungen und eigenen Dateien. Um sie wieder zu benutzen, installieren Sie OpenW3D Renegade in diesen Ordner. Wenn Sie sie nicht mehr brauchen, löschen Sie den Ordner.
