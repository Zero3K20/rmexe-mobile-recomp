// ============================================================================
// ios/ios_rom_picker.mm
// Native iOS UIDocumentPickerViewController bridge for importing .zip/.jar/.sp
// ROMs and folders directly from the Files app / iCloud Drive into ~/Documents.
// Compiled with -fobjc-arc on iOS targets only.
// ============================================================================

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>

#if __has_include(<UniformTypeIdentifiers/UniformTypeIdentifiers.h>)
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#define RMEXE_HAVE_UTTYPE 1
#else
#define RMEXE_HAVE_UTTYPE 0
#endif

#include <string>
#include <vector>

extern "C" void rmexe_native_submit_rom_import_paths(const char* const* paths,
                                                     int count,
                                                     const char* dest_root,
                                                     int preferred_slot);
extern "C" void rmexe_native_submit_rom_import_cancelled();

@interface RmexeRomPickerDelegate : NSObject <UIDocumentPickerDelegate, UIAdaptivePresentationControllerDelegate>
@property (nonatomic, copy) NSString* destRoot;
@property (nonatomic, assign) int preferredSlot;
@property (nonatomic, assign) BOOL finished;
@end

static RmexeRomPickerDelegate* g_active_picker_delegate = nil;

@implementation RmexeRomPickerDelegate

- (void)finishCancelledIfNeeded {
    if (self.finished) return;
    self.finished = YES;
    g_active_picker_delegate = nil;
    rmexe_native_submit_rom_import_cancelled();
}

- (void)documentPicker:(UIDocumentPickerViewController*)controller didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    (void)controller;
    if (self.finished) return;
    self.finished = YES;
    NSString* dest = [self.destRoot copy];
    int slot = self.preferredSlot;
    g_active_picker_delegate = nil;

    if (!urls || urls.count == 0) {
        rmexe_native_submit_rom_import_cancelled();
        return;
    }

    NSArray<NSURL*>* pickedUrls = [urls copy];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSMutableArray<NSURL*>* scoped = [NSMutableArray arrayWithCapacity:pickedUrls.count];
        std::vector<std::string> path_strs;
        path_strs.reserve(pickedUrls.count);

        for (NSURL* url in pickedUrls) {
            if ([url startAccessingSecurityScopedResource]) {
                [scoped addObject:url];
            }
            NSString* p = url.path;
            if (p && p.length > 0) {
                path_strs.emplace_back(p.UTF8String);
            }
        }

        std::vector<const char*> c_paths;
        c_paths.reserve(path_strs.size());
        for (const auto& s : path_strs) c_paths.push_back(s.c_str());

        const char* dest_c = dest ? dest.UTF8String : "";
        rmexe_native_submit_rom_import_paths(c_paths.data(), static_cast<int>(c_paths.size()), dest_c, slot);

        for (NSURL* url in scoped) {
            [url stopAccessingSecurityScopedResource];
        }
    });
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)controller {
    (void)controller;
    [self finishCancelledIfNeeded];
}

- (void)presentationControllerDidDismiss:(UIPresentationController*)presentationController {
    (void)presentationController;
    [self finishCancelledIfNeeded];
}

@end

static UIViewController* rmexe_find_top_view_controller(void) {
    UIWindow* keyWin = nil;
    if (@available(iOS 13.0, *)) {
        for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
            if (![scene isKindOfClass:[UIWindowScene class]]) continue;
            UIWindowScene* ws = (UIWindowScene*)scene;
            if (ws.activationState == UISceneActivationStateForegroundActive) {
                for (UIWindow* w in ws.windows) {
                    if (w.isKeyWindow) { keyWin = w; break; }
                }
                if (!keyWin && ws.windows.count > 0) keyWin = ws.windows.firstObject;
                if (keyWin) break;
            }
        }
        if (!keyWin) {
            for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
                if (![scene isKindOfClass:[UIWindowScene class]]) continue;
                UIWindowScene* ws = (UIWindowScene*)scene;
                if (ws.windows.count > 0) { keyWin = ws.windows.firstObject; break; }
            }
        }
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (!keyWin) {
        keyWin = UIApplication.sharedApplication.keyWindow;
    }
#pragma clang diagnostic pop

    UIViewController* vc = keyWin.rootViewController;
    while (vc.presentedViewController && !vc.presentedViewController.isBeingDismissed) {
        vc = vc.presentedViewController;
    }
    return vc;
}

extern "C" bool rmexe_ios_open_rom_picker(const char* dest_root, int preferred_slot, int folders_only) {
    NSString* dest = dest_root ? [NSString stringWithUTF8String:dest_root] : @"";
    BOOL pickFolders = (folders_only != 0);

    dispatch_async(dispatch_get_main_queue(), ^{
        UIViewController* presenter = rmexe_find_top_view_controller();
        if (!presenter) {
            rmexe_native_submit_rom_import_cancelled();
            return;
        }

        UIDocumentPickerViewController* picker = nil;
#if RMEXE_HAVE_UTTYPE
        if (@available(iOS 14.0, *)) {
            NSArray<UTType*>* types = pickFolders ? @[UTTypeFolder] : @[UTTypeItem];
            picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:NO];
        }
#endif
        if (!picker) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            NSArray<NSString*>* utis = pickFolders ? @[@"public.folder"] : @[@"public.item"];
            picker = [[UIDocumentPickerViewController alloc] initWithDocumentTypes:utis inMode:UIDocumentPickerModeOpen];
#pragma clang diagnostic pop
        }

        if (!picker) {
            rmexe_native_submit_rom_import_cancelled();
            return;
        }

        picker.allowsMultipleSelection = !pickFolders;
        picker.shouldShowFileExtensions = YES;

        RmexeRomPickerDelegate* delegate = [[RmexeRomPickerDelegate alloc] init];
        delegate.destRoot = dest;
        delegate.preferredSlot = preferred_slot;
        delegate.finished = NO;
        g_active_picker_delegate = delegate;

        picker.delegate = delegate;
        picker.presentationController.delegate = delegate;

        [presenter presentViewController:picker animated:YES completion:nil];
    });

    return true;
}
