@echo off
rem The release build.  The JDK and the SDK are JAVA_HOME's and ANDROID_HOME's (or local.properties'); a machine
rem that needs others names them in local.bat beside this file, which git leaves alone.
cd /d "%~dp0"
if exist local.bat call .\local.bat
call .\gradlew.bat assembleRelease %*
