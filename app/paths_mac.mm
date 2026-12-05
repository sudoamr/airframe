#include "tewaza/app/paths_mac.h"

#import <Foundation/Foundation.h>

#include "base/apple/bundle_locations.h"
#include "base/apple/foundation_util.h"
#include "base/base_paths.h"
#include "base/environment.h"
#include "base/path_service.h"
#include "base/strings/sys_string_conversions.h"
#include "content/public/common/content_paths.h"

namespace tewaza {

namespace {

constexpr char kFrameworkName[] = "Tewaza Framework.framework";
constexpr char kHelperName[] = "Tewaza Helper";

// <App>.app/Contents, from the server or from any helper.
base::FilePath GetContentsPath() {
  base::FilePath path;
  base::PathService::Get(base::FILE_EXE, &path);
  // Helpers live inside the framework. (Not IsBackgroundOnlyProcess(): the
  // server itself is LSUIElement too, so it has no Dock icon.)
  const bool is_helper =
      path.value().find(".framework/Versions/A/Helpers/") != std::string::npos;
  if (is_helper) {
    // A helper: <App>/Contents/Frameworks/<FW>.framework/Versions/A/Helpers/
    //           <Helper>.app/Contents/MacOS/<Helper>
    for (int i = 0; i < 9; ++i) {
      path = path.DirName();
    }
  } else {
    // The server: <App>/Contents/MacOS/<App>
    path = path.DirName().DirName();
  }
  DCHECK_EQ("Contents", path.BaseName().value());
  return path;
}

}  // namespace

void OverrideBundlePaths() {
  const base::FilePath contents = GetContentsPath();
  base::apple::SetOverrideFrameworkBundlePath(
      contents.Append("Frameworks").Append(kFrameworkName));
  base::apple::SetOverrideOuterBundlePath(contents.DirName());
  base::PathService::OverrideAndCreateIfNeeded(
      content::CHILD_PROCESS_EXE,
      base::apple::FrameworkBundlePath()
          .Append("Helpers")
          .Append(std::string(kHelperName) + ".app")
          .Append("Contents")
          .Append("MacOS")
          .Append(kHelperName),
      /*is_absolute=*/true, /*create=*/false);
  base::apple::SetBaseBundleIDOverride(
      base::SysNSStringToUTF8(base::apple::OuterBundle().bundleIdentifier));
}

base::FilePath GetResourcesPakPath() {
  NSString* path = [base::apple::FrameworkBundle() pathForResource:@"tewaza"
                                                            ofType:@"pak"];
  return base::FilePath(path.fileSystemRepresentation);
}

base::FilePath GetHomeDir() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (std::optional<std::string> home = env->GetVar("TEWAZA_HOME");
      home && !home->empty()) {
    return base::FilePath(*home);
  }
  base::FilePath dir;
  base::PathService::Get(base::DIR_APP_DATA, &dir);
  return dir.Append("Tewaza");
}

}  // namespace tewaza
