// version.h -- the version in inFAMOUS 2.exe's file properties. Set it for each release, to the same version as
// Setup.exe's (the three [assembly: ...Version] lines in ..\setup_exe\SetupWizard.cs): SignPath Foundation asks for one
// product version for everything signed in a build, and .github\workflows\programs.yml signs nothing when they differ.
#define PORT_VERSION_NUMBERS 0,7,4,0
#define PORT_VERSION_FILE    "0.7.4.0"
#define PORT_VERSION_PRODUCT "0.7.4"
