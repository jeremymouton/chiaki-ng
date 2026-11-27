#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>
#include "tvview.h"
#include "tvmenu.h"
#include "qmlmainwindow.h"
#include <QJsonDocument>

// Keep the shortcut visible without taking keyboard focus from the stream.
@interface ChiakiPictureButton : NSButton
@property (nonatomic, strong) NSTrackingArea* hoverArea;
@end
@implementation ChiakiPictureButton
- (void)updateTrackingAreas
{
    [super updateTrackingAreas];
    if (self.hoverArea)
        [self removeTrackingArea:self.hoverArea];
    self.hoverArea = [[NSTrackingArea alloc]
        initWithRect:NSZeroRect
             options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
               owner:self
            userInfo:nil];
    [self addTrackingArea:self.hoverArea];
}
- (void)mouseEntered:(NSEvent*)event
{
    self.alphaValue = 1;
    [NSCursor.arrowCursor set];
}
- (void)mouseExited:(NSEvent*)event
{
    self.alphaValue = 0.8;
}
@end

@interface ChiakiMenuHandler : NSObject <WKScriptMessageHandler, WKNavigationDelegate>
@property (nonatomic, assign) TvMenu* owner;
@property (nonatomic, assign) QmlMainWindow* window;
- (void)openPicture:(id)sender;
@end

@implementation ChiakiMenuHandler
- (void)openPicture:(id)sender
{
    if (self.window)
        self.window->togglePictureMenu();
}
- (void)userContentController:(WKUserContentController*)controller
      didReceiveScriptMessage:(WKScriptMessage*)msg
{
    if (!self.owner || !msg.frameInfo.mainFrame || ![msg.body isKindOfClass:NSDictionary.class])
        return;
    NSData* data = [NSJSONSerialization dataWithJSONObject:msg.body options:0 error:nil];
    if (data.length <= 16384)
        self.owner->receive(QJsonDocument::fromJson(QByteArray::fromNSData(data)).object());
}
- (void)webView:(WKWebView*)view
    decidePolicyForNavigationAction:(WKNavigationAction*)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decision
{
    decision(
        [action.request.URL.absoluteString isEqualToString:@"about:blank"] && action.targetFrame.mainFrame
            ? WKNavigationActionPolicyAllow
            : WKNavigationActionPolicyCancel);
}
- (void)webViewWebContentProcessDidTerminate:(WKWebView*)view
{
    if (self.owner)
        self.owner->webProcessEnded();
}
@end

namespace {
class MacTvView final : public TvView {
    WKWebView* view;
    ChiakiMenuHandler* handler;
    ChiakiPictureButton* corner;
    NSMenuItem* streamMenu;
    NSMenuItem* pictureItem;
    NSTimer* snapshots = nil;

public:
    MacTvView(QmlMainWindow* window, TvMenu* owner)
    {
        auto config = [[WKWebViewConfiguration alloc] init];
        config.websiteDataStore = WKWebsiteDataStore.nonPersistentDataStore;
        handler = [[ChiakiMenuHandler alloc] init];
        handler.owner = owner;
        handler.window = window;
        [config.userContentController addScriptMessageHandler:handler name:@"chiaki"];
        auto parent = (__bridge NSView*)reinterpret_cast<void*>(window->winId());
        view = [[WKWebView alloc] initWithFrame:parent.bounds configuration:config];
        view.wantsLayer = YES;
        view.navigationDelegate = handler;
        view.hidden = YES;
        [parent addSubview:view];
        // CHIAKI_TV_SNAPSHOT=<png path> saves the visible menu once a second, for checks from a
        // shell that macOS does not let capture the screen.
        if (const QByteArray path = qgetenv("CHIAKI_TV_SNAPSHOT"); !path.isEmpty()) {
            NSString* file = [NSString stringWithUTF8String:path.constData()];
            WKWebView* web = view;
            snapshots = [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer*) {
                if (web.hidden)
                    return;
                [web takeSnapshotWithConfiguration:nil completionHandler:^(NSImage* image, NSError*) {
                    auto rep = [[NSBitmapImageRep alloc] initWithData:image.TIFFRepresentation];
                    [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:file atomically:YES];
                }];
            }];
        }
        corner = [ChiakiPictureButton
            buttonWithTitle:NSLocalizedString(@"Live picture", nil)
                      image:[NSImage imageWithSystemSymbolName:@"slider.horizontal.3" accessibilityDescription:nil]
                     target:handler
                     action:@selector(openPicture:)];
        corner.bordered = NO;
        corner.imagePosition = NSImageLeading;
        corner.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:10
                                                                                     weight:NSFontWeightMedium];
        corner.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
        corner.contentTintColor = [NSColor colorWithRed:0.965 green:0.965 blue:0.988 alpha:1];
        corner.wantsLayer = YES;
        corner.layer.cornerRadius = 13;
        corner.layer.borderWidth = 1;
        corner.layer.borderColor = [NSColor colorWithWhite:1 alpha:0.12].CGColor;
        corner.layer.backgroundColor = [NSColor colorWithRed:0.05 green:0.055 blue:0.09 alpha:0.5].CGColor;
        corner.toolTip = NSLocalizedString(@"Open live picture settings (Command-O)", nil);
        corner.alphaValue = 0.8;
        corner.hidden = YES;
        [parent addSubview:corner];

        streamMenu = [[NSMenuItem alloc] initWithTitle:NSLocalizedString(@"Stream", nil)
                                                action:nil
                                         keyEquivalent:@""];
        NSMenu* menu = [[NSMenu alloc] initWithTitle:streamMenu.title];
        menu.autoenablesItems = NO;
        pictureItem = [menu addItemWithTitle:NSLocalizedString(@"Live picture…", nil)
                                      action:@selector(openPicture:)
                               keyEquivalent:@"o"];
        pictureItem.target = handler;
        pictureItem.enabled = NO;
        streamMenu.submenu = menu;
        [NSApp.mainMenu addItem:streamMenu];
    }
    ~MacTvView() override
    {
        handler.owner = nullptr;
        handler.window = nullptr;
        [snapshots invalidate];
        [streamMenu.menu removeItem:streamMenu];
        [corner removeFromSuperview];
        view.navigationDelegate = nil;
        [view.configuration.userContentController removeScriptMessageHandlerForName:@"chiaki"];
        [view removeFromSuperview];
    }
    void load(const QString& html) override { [view loadHTMLString:html.toNSString() baseURL:nil]; }
    void evaluate(const QString& script) override
    {
        [view evaluateJavaScript:script.toNSString() completionHandler:nil];
    }
    void layout(const QRect& panel, const QRect& cornerRect) override
    {
        NSView* parent = view.superview;
        const auto frame = [parent](const QRect& r) {
            return NSMakeRect(r.x(), parent.flipped ? r.y() : NSHeight(parent.bounds) - r.y() - r.height(),
                r.width(), r.height());
        };
        view.frame = frame(panel);
        corner.frame = frame(cornerRect);
    }
    void show(bool visible, bool playing, bool cornerVisible) override
    {
        view.hidden = !visible;
        corner.hidden = !cornerVisible;
        pictureItem.enabled = playing;
    }
    bool cornerHovered() const override
    {
        if (corner.hidden)
            return false;
        const NSPoint mouse = [corner convertPoint:corner.window.mouseLocationOutsideOfEventStream fromView:nil];
        return NSPointInRect(mouse, corner.bounds);
    }
    void focus(bool web) override { [view.window makeFirstResponder:web ? view : view.superview]; }
};
}

std::unique_ptr<TvView> TvView::create(QmlMainWindow* window, TvMenu* menu)
{
    return std::make_unique<MacTvView>(window, menu);
}
