#import <UIKit/UIKit.h>
#include <SDL2/SDL_syswm.h>
#include "mobile.hpp"

@interface JedGBPicker : NSObject <UIDocumentPickerDelegate>
@end

@implementation JedGBPicker
- (void)documentPicker:(UIDocumentPickerViewController*)picker didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    NSURL* source = urls.firstObject;
    if (!source) return;
    NSURL* docs = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    NSURL* copy = [docs URLByAppendingPathComponent:source.lastPathComponent];
    const BOOL scoped = [source startAccessingSecurityScopedResource];
    if (![source.URLByStandardizingPath isEqual:copy.URLByStandardizingPath]) {
        NSData* data = [NSData dataWithContentsOfURL:source];
        if (data) [data writeToURL:copy atomically:YES];      // the .sav beside it is left alone
    }
    if (scoped) [source stopAccessingSecurityScopedResource];

    SDL_Event ev;
    SDL_zero(ev);
    ev.type = SDL_DROPFILE;
    ev.drop.file = SDL_strdup(copy.fileSystemRepresentation);
    SDL_PushEvent(&ev);
}
@end

bool jedgb_mobile_pick_rom(SDL_Window* window) {
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(window, &info)) return false;
    UIViewController* root = info.info.uikit.window.rootViewController;
    if (!root) return false;

    static JedGBPicker* delegate = nil;
    if (!delegate) delegate = [JedGBPicker new];
    // "public.data": .gb files have no system type of their own
    UIDocumentPickerViewController* picker =
        [[UIDocumentPickerViewController alloc] initWithDocumentTypes:@[ @"public.data" ] inMode:UIDocumentPickerModeImport];
    picker.delegate = delegate;
    [root presentViewController:picker animated:YES completion:nil];
    return true;
}
