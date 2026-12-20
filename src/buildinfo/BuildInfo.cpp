// Placeholder for the build information JSON. The section is overwritten after linking
// by cmakeModules/StampBuildInfo.cmake (objcopy --update-section), so the stamp changes
// only when the image is actually rebuilt. Read it with: strings <image> | grep BuildInfo
extern "C" {
__attribute__((used, retain, section(".buildinfo"))) const char hw_build_info[1024] = "{\"BuildInfo\":\"unstamped\"}";
}
