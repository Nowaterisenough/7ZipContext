#import <AppKit/AppKit.h>
#include <QStringList>
#include <functional>

using FileHandler = std::function<void(const QStringList&)>;

@interface ArchiveServices : NSObject {
@public
    FileHandler handler;
}
@end

@implementation ArchiveServices
- (void)receive:(NSPasteboard*)pasteboard operation:(QString)operation error:(NSString**)error {
    NSArray* files = [pasteboard readObjectsForClasses:@[[NSURL class]]
        options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    QStringList args{operation};
    for (NSURL* url in files) if (url.isFileURL) args.append(QString::fromNSString(url.path));
    if (args.size() == 1) {
        for (NSString* path in [pasteboard propertyListForType:@"NSFilenamesPboardType"])
            args.append(QString::fromNSString(path));
    }
    if (args.size() > 1 && handler) handler(args);
    else if (error) *error = @"请选择本地文件或文件夹";
}
- (void)extractFiles:(NSPasteboard*)pasteboard userData:(NSString*)data error:(NSString**)error {
    [self receive:pasteboard operation:QStringLiteral("--extract") error:error];
}
- (void)compressFiles:(NSPasteboard*)pasteboard userData:(NSString*)data error:(NSString**)error {
    [self receive:pasteboard operation:QStringLiteral("--compress") error:error];
}
@end

void SetFinderServices(FileHandler handler) {
    static ArchiveServices* provider;
    if (!handler) {
        NSApp.servicesProvider = nil;
        provider = nil;
        return;
    }
    provider = [ArchiveServices new];
    provider->handler = std::move(handler);
    NSApp.servicesProvider = provider;
}
