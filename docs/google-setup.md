# Connecting Google Drive and Google Photos

Exporting to both works without any setup: the app hands the picture to the Google Photos or Drive app on the phone, and you confirm there.

With the setup below, "Connect" in the export sheet also works, and pictures upload straight from the app. Google only allows this for apps whose signing key it knows, so it has to be done once by whoever builds the app. It is free and takes about ten minutes.

## 1. Use your own signing key

Every computer has its own debug key, and GitHub makes a new one for each build. Google would see each of them as a different app, and Android would refuse to install one over the other. One key of your own avoids that.

```powershell
keytool -genkeypair -v -keystore darksky.jks -alias darksky -keyalg RSA -keysize 4096 -validity 10000
```

`keytool` comes with Android Studio, in `C:\Program Files\Android\Android Studio\jbr\bin`.

Next to `gradlew`, create `keystore.properties`:

```properties
storeFile=darksky.jks
storePassword=...
keyAlias=darksky
keyPassword=...
```

Both files are in `.gitignore`. Never commit them, and keep a copy of the `.jks` somewhere safe: without it you cannot update an installed app.

Print the key's SHA-1 fingerprint:

```powershell
.\gradlew.bat :app:signingReport
```

Use the SHA-1 listed under `Variant: release`.

## 2. Register the app with Google

In the [Google Cloud console](https://console.cloud.google.com/):

1. Create a project, for example "DarkSky Stacker".
2. Under APIs & Services, Library, enable **Google Drive API** and **Photos Library API**.
3. Under Google Auth Platform, fill in Branding. Under Audience choose External, leave the status at Testing, and add your own Google address as a test user.
4. Under Data Access, add these two scopes:
   - `https://www.googleapis.com/auth/drive.file`
   - `https://www.googleapis.com/auth/photoslibrary.appendonly`
5. Under Clients, create a client of type **Android** with the package name `com.darksky.stacker` and the SHA-1 from step 1.

Nothing needs to be copied into the app. Google recognises it by package name and key. New clients can take a few minutes to start working.

## 3. Connect

Install the release build, open a finished stack, tap Export, then Connect next to Google Drive or Google Photos.

While the project's status is Testing, Google ends the permission after seven days, and the app asks for it again at the next upload. Setting the status to In production lifts that limit. You will then see a warning that Google has not verified the app, which you can accept for your own account.

## What the app can and cannot do

- Drive: it can only see files it created itself.
- Photos: it can add pictures and albums. It cannot see your library.
- Access tokens stay in memory and are sent only to `www.googleapis.com` and `photoslibrary.googleapis.com`.
- "Disconnect Google account" withdraws the permission at Google. You can also do that at <https://myaccount.google.com/connections>.
