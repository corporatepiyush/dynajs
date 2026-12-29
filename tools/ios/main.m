#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include "dyna-ui-backend.h"

int dyn_cli_main(int argc, char** argv);

static void dyn_ios_set_kb_inset(CGFloat pts)
{
    CGFloat scale = [UIScreen mainScreen].nativeScale;
    float px = pts > 0 ? (float)(pts * (scale > 0 ? scale : 1.0)) : 0.0f;
    SDL_SetFloatProperty(SDL_GetGlobalProperties(), DYN_UIB_KEYBOARD_PROP, px);
}

static void dyn_ios_install_keyboard_observers(void)
{
    NSNotificationCenter* nc = [NSNotificationCenter defaultCenter];
    [nc addObserverForName:UIKeyboardWillChangeFrameNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification* note) {
                    NSValue* v = note.userInfo[UIKeyboardFrameEndUserInfoKey];
                    if (!v)
                        return;
                    CGRect endFrame = [v CGRectValue];
                    CGRect screen = [UIScreen mainScreen].bounds;
                    CGFloat overlap = CGRectGetMaxY(screen) - CGRectGetMinY(endFrame);
                    if (overlap < 0)
                        overlap = 0;
                    dyn_ios_set_kb_inset(overlap);
                }];
    [nc addObserverForName:UIKeyboardWillHideNotification
                    object:nil
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(__unused NSNotification* note) {
                    dyn_ios_set_kb_inset(0);
                }];
}

int main(int argc, char** argv)
{
    @autoreleasepool {
        NSArray<NSString*>* dirs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        NSString* docs = dirs.firstObject;
        NSString* bundled = [[NSBundle mainBundle] pathForResource:@"dynajs-app" ofType:@"js"];
        static char name[] = "dynajs", window_flag[] = "--window";
        char script[1024], log_path[1024];
        char* args[] = { name, script, window_flag, NULL };
        int fd;
        (void)argc;
        (void)argv;
        if (!docs || !bundled)
            return 1;
        snprintf(log_path, sizeof(log_path), "%s/dynajs.log", docs.fileSystemRepresentation);
        fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            close(fd);
        }
        setvbuf(stdout, NULL, _IOLBF, 0);
        setvbuf(stderr, NULL, _IONBF, 0);
        NSString* dest = [docs stringByAppendingPathComponent:@"app.js"];
        NSError* err = nil;
        NSFileManager* fm = [NSFileManager defaultManager];
        [fm removeItemAtPath:dest error:nil];
        if (![fm copyItemAtPath:bundled toPath:dest error:&err]) {
            fprintf(stderr, "dynajs: could not copy dynajs-app.js to %s: %s\n",
                dest.fileSystemRepresentation, err ? err.localizedDescription.UTF8String : "unknown error");
            return 1;
        }
        snprintf(script, sizeof(script), "%s", dest.fileSystemRepresentation);
        if (chdir(docs.fileSystemRepresentation) != 0)
            return 1;
        dyn_ios_install_keyboard_observers();
        return dyn_cli_main(4, args);
    }
}
