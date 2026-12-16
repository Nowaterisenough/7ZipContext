#import <Foundation/Foundation.h>
#import <CommonCrypto/CommonDigest.h>
#include <signal.h>
#include <sys/file.h>
#include <stdio.h>
#include <unistd.h>

namespace {
bool Run(NSString* program, NSArray<NSString*>* arguments, int timeout = 120) {
    NSTask* task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:program];
    task.arguments = arguments;
    task.standardInput = NSFileHandle.fileHandleWithNullDevice;
    if (![task launchAndReturnError:nil]) return false;
    for (int i = 0; i < timeout * 10 && task.running; ++i) usleep(100000);
    if (task.running) kill(task.processIdentifier, SIGKILL);
    [task waitUntilExit];
    return task.terminationReason == NSTaskTerminationReasonExit && task.terminationStatus == 0;
}

bool Matches(NSString* package, NSString* expected) {
    if (![package.stringByResolvingSymlinksInPath isEqual:package]) return false;
    NSData* data = [NSData dataWithContentsOfFile:package options:NSDataReadingMappedIfSafe error:nil];
    if (!data.length || data.length > 512 * 1024 * 1024) return false;
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data.bytes, static_cast<CC_LONG>(data.length), digest);
    NSMutableString* sha = [NSMutableString string];
    for (auto byte : digest) [sha appendFormat:@"%02x", byte];
    return [sha isEqual:expected];
}

NSString* BundleVersion(NSString* app) {
    NSString* plist = [app stringByAppendingPathComponent:@"Contents/Info.plist"];
    NSDictionary* info = [NSDictionary dictionaryWithContentsOfURL:[NSURL fileURLWithPath:plist] error:nil];
    if (![info[@"CFBundleIdentifier"] isEqual:@"com.nowaterisenough.7zipcontext"] ||
        ![info[@"CFBundleExecutable"] isEqual:@"NestZip"]) return nil;
    return info[@"CFBundleShortVersionString"];
}

NSString* Install(NSString* target, NSString* package, NSString* version, NSString* stage) {
    NSFileManager* files = NSFileManager.defaultManager;
    NSString* mount = [stage stringByAppendingPathComponent:@"image"];
    NSString* source = [mount stringByAppendingPathComponent:@"NestZip.app"];
    NSString* candidate = [stage stringByAppendingPathComponent:@"NestZip.app"];
    if (![files createDirectoryAtPath:mount withIntermediateDirectories:NO attributes:nil error:nil] ||
        !Run(@"/usr/bin/hdiutil", @[@"attach", @"-readonly", @"-nobrowse", @"-noautoopen", @"-mountpoint", mount, package]))
        return @"无法挂载更新磁盘映像";
    const bool copied = [source.stringByResolvingSymlinksInPath isEqual:source] &&
        [BundleVersion(source) isEqual:version] && Run(@"/usr/bin/ditto", @[source, candidate]);
    if (!Run(@"/usr/bin/hdiutil", @[@"detach", mount])) return @"无法卸载更新磁盘映像";
    if (!copied || ![BundleVersion(candidate) isEqual:version]) return @"无法复制对应版本的 NestZip";
    if (!Run(@"/usr/bin/codesign", @[@"--verify", @"--deep", @"--strict", candidate])) return @"应用签名校验失败";

    // Stage on the same volume so a crash cannot leave the application path empty.
    auto swap = [&] { return renamex_np(target.fileSystemRepresentation, candidate.fileSystemRepresentation, RENAME_SWAP) == 0; };
    if (!swap()) return @"无法替换应用，请检查所在目录的写入权限";
    NSString* executable = [target stringByAppendingPathComponent:@"Contents/MacOS/NestZip"];
    if (Run(executable, @[@"--smoke-test"], 30)) return nil;
    if (!swap()) return [@"启动检查失败，原应用保存在 " stringByAppendingString:candidate];
    return @"新版启动检查失败，已恢复原应用";
}
}

int main(int argc, char** argv) {
    @autoreleasepool {
        if (argc != 6) return 2;
        NSArray<NSString*>* args = NSProcessInfo.processInfo.arguments;
        NSString* target = args[0].stringByResolvingSymlinksInPath.stringByDeletingLastPathComponent
            .stringByDeletingLastPathComponent.stringByDeletingLastPathComponent;
        NSString* package = args[1];
        NSString* version = args[3];
        NSString* folder = package.stringByDeletingLastPathComponent;
        NSString* result = [folder stringByAppendingPathComponent:@"update-result.json"];
        const pid_t parent = args[4].intValue;
        if (parent < 1 || !package.isAbsolutePath || ![target.pathExtension isEqual:@"app"]) return 2;
        NSString* error = nil;
        for (int i = 0; i < 1200 && kill(parent, 0) == 0; ++i) usleep(100000);
        const bool exited = kill(parent, 0) == -1 && errno == ESRCH;
        const int lock = open(target.fileSystemRepresentation, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        NSString* current = BundleVersion(target);
        if (!exited || lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
            error = @"应用仍在运行或正在更新";
        } else if (!current || [current compare:version options:NSNumericSearch] != NSOrderedAscending) {
            error = @"安装版本与更新目标不符";
        } else if (!Matches(package, args[2])) {
            error = @"更新磁盘映像的校验值已变更";
        } else {
            NSString* name = [@".NestZip-" stringByAppendingString:NSUUID.UUID.UUIDString];
            NSString* stage = [target.stringByDeletingLastPathComponent stringByAppendingPathComponent:name];
            NSFileManager* files = NSFileManager.defaultManager;
            if (![files createDirectoryAtPath:stage withIntermediateDirectories:NO
                                   attributes:@{NSFilePosixPermissions: @0700} error:nil]) {
                error = @"无法在应用所在目录创建更新文件夹";
            } else {
                error = Install(target, package, version, stage);
                // Keep the backup if rolling back failed. Never descend into a mounted image.
                NSString* mount = [stage stringByAppendingPathComponent:@"image"];
                if ([BundleVersion(target) isEqual:(error ? current : version)] &&
                    (rmdir(mount.fileSystemRepresentation) == 0 || errno == ENOENT))
                    [files removeItemAtPath:stage error:nil];
            }
        }
        if (lock >= 0) close(lock);
        NSDictionary* report = @{@"success": @(!error), @"version": version, @"error": error ?: @""};
        NSData* data = [NSJSONSerialization dataWithJSONObject:report options:0 error:nil];
        [data writeToFile:result atomically:YES];
        if (exited && [args[5] isEqual:@"restart"])
            Run(@"/usr/bin/open", @[@"-g", @"-j", target, @"--args", @"--tray"]);
        return error ? 1 : 0;
    }
}
