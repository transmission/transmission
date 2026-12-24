// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#include <array>

#import "ProgressBarView.h"
#import "TorrentTableView.h"
#import "Torrent.h"
#import "NSApplicationAdditions.h"

static CGFloat const kPiecesTotalPercent = 0.6;
static NSInteger const kMaxPieces = 18 * 18;
static CGFloat const kBarHeight = 6.0;
static CGFloat const kMinimalCornerRadius = 5.0;
static CGFloat const kMinimalAlpha = 0.27;
static CGFloat const kMutedAlpha = 0.4;

@interface ProgressBarView ()

@property(nonatomic, readonly) NSUserDefaults* fDefaults;

@property(nonatomic, strong) NSBitmapImageRep* fPiecesBitmap;

@property(nonatomic, readonly) NSColor* fBluePieceColor;

@end

@implementation ProgressBarView

+ (ProgressBarView*)sharedInstance
{
    static ProgressBarView* sSharedInstance = [[ProgressBarView alloc] init];
    return sSharedInstance;
}

- (instancetype)init
{
    if ((self = [super init]))
    {
        _fDefaults = NSUserDefaults.standardUserDefaults;

        _fPiecesBitmap = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nil pixelsWide:kMaxPieces pixelsHigh:1
                                                              bitsPerSample:8
                                                            samplesPerPixel:4
                                                                   hasAlpha:YES
                                                                   isPlanar:NO
                                                             colorSpaceName:NSCalibratedRGBColorSpace
                                                                bytesPerRow:0
                                                               bitsPerPixel:0];

        _fBluePieceColor = [NSColor colorWithCalibratedRed:0.0 green:0.4 blue:0.8 alpha:1.0];
    }
    return self;
}

- (void)drawBarInRect:(NSRect)barRect forTableView:(TorrentTableView*)tableView withTorrent:(Torrent*)torrent
{
    BOOL const minimal = [self.fDefaults boolForKey:@"SmallView"];
    CGFloat const piecesBarPercent = tableView.piecesBarPercent;

    //the bar is slim, and grows to the full height as the pieces bar appears
    if (!minimal)
    {
        CGFloat const height = kBarHeight + (NSHeight(barRect) - kBarHeight) * piecesBarPercent;
        barRect = NSInsetRect(barRect, 0.0, (NSHeight(barRect) - height) / 2.0);
    }
    else
    {
        //the compact bar sits behind the title, so it starts slightly before it
        barRect.origin.x -= kMinimalCornerRadius;
        barRect.size.width += kMinimalCornerRadius;
    }
    CGFloat const radius = minimal ? kMinimalCornerRadius : kBarHeight / 2.0;

    [NSGraphicsContext saveGraphicsState];

    //an opaque backing with a thin rim keeps the bar legible on a selected row
    if (!minimal)
    {
        [NSColor.textBackgroundColor setFill];
        [[NSBezierPath bezierPathWithRoundedRect:NSInsetRect(barRect, -1.0, -1.0) xRadius:radius + 1.0 yRadius:radius + 1.0] fill];
    }

    [[NSBezierPath bezierPathWithRoundedRect:barRect xRadius:radius yRadius:radius] addClip];

    if (piecesBarPercent > 0.0)
    {
        NSRect piecesBarRect, regularBarRect;
        NSDivideRect(barRect, &piecesBarRect, &regularBarRect, floor(NSHeight(barRect) * kPiecesTotalPercent * piecesBarPercent), NSMaxYEdge);

        [self drawRegularBar:regularBarRect forTorrent:torrent minimal:minimal];
        [self drawPiecesBar:piecesBarRect forTorrent:torrent minimal:minimal];
    }
    else
    {
        torrent.previousFinishedPieces = nil;

        [self drawRegularBar:barRect forTorrent:torrent minimal:minimal];
    }

    [NSGraphicsContext restoreGraphicsState];
}

- (void)drawRegularBar:(NSRect)barRect forTorrent:(Torrent*)torrent minimal:(BOOL)minimal
{
    void (^fill)(NSRect, NSColor*, CGFloat) = ^(NSRect rect, NSColor* color, CGFloat alpha) {
        [[color colorWithAlphaComponent:minimal ? alpha * kMinimalAlpha : alpha] setFill];
        NSRectFillUsingOperation(rect, NSCompositingOperationSourceOver);
    };

    NSRect haveRect, missingRect;
    NSDivideRect(barRect, &haveRect, &missingRect, round(torrent.progress * NSWidth(barRect)), NSMinXEdge);

    if (!NSIsEmptyRect(haveRect))
    {
        if (torrent.active && torrent.checking)
        {
            fill(haveRect, NSColor.systemYellowColor, 1.0);
        }
        else if (torrent.active && torrent.seeding)
        {
            NSRect ratioHaveRect, ratioRemainingRect;
            NSDivideRect(haveRect, &ratioHaveRect, &ratioRemainingRect, round(torrent.progressStopRatio * NSWidth(haveRect)), NSMinXEdge);

            fill(ratioHaveRect, NSColor.systemGreenColor, 1.0);
            fill(ratioRemainingRect, NSColor.systemGreenColor, kMutedAlpha);
        }
        else if (torrent.active)
        {
            fill(haveRect, NSColor.systemBlueColor, 1.0);
        }
        else if (torrent.waitingToStart)
        {
            fill(haveRect, torrent.allDownloaded ? NSColor.systemGreenColor : NSColor.systemBlueColor, kMutedAlpha);
        }
        else
        {
            fill(haveRect, torrent.error ? NSColor.systemRedColor : NSColor.systemGrayColor, 1.0);
        }
    }

    if (!torrent.allDownloaded)
    {
        CGFloat const widthRemaining = round(NSWidth(barRect) * torrent.progressLeft);

        NSRect wantedRect;
        NSDivideRect(missingRect, &wantedRect, &missingRect, widthRemaining, NSMinXEdge);

        //not-available section
        if (torrent.active && !torrent.checking && torrent.availableDesired < 1.0 && [self.fDefaults boolForKey:@"DisplayProgressBarAvailable"])
        {
            NSRect unavailableRect;
            NSDivideRect(wantedRect, &wantedRect, &unavailableRect, round(NSWidth(wantedRect) * torrent.availableDesired), NSMinXEdge);

            fill(unavailableRect, NSColor.systemRedColor, kMutedAlpha);
        }

        //remaining section
        fill(wantedRect, NSColor.systemGrayColor, 0.22);
    }

    //unwanted section
    if (!NSIsEmptyRect(missingRect))
    {
        if (!torrent.magnet)
        {
            fill(missingRect, NSColor.systemGrayColor, 0.4);
        }
        else
        {
            fill(missingRect, NSColor.systemRedColor, kMutedAlpha);
        }
    }
}

- (void)drawPiecesBar:(NSRect)barRect forTorrent:(Torrent*)torrent minimal:(BOOL)minimal
{
    // Fill a solid color bar for magnet links
    if (torrent.magnet)
    {
        if (NSApp.darkMode)
        {
            [NSColor.controlColor set];
        }
        else
        {
            [[NSColor colorWithCalibratedWhite:1.0 alpha:minimal ? 0.25 : 1.0] set];
        }
        NSRectFillUsingOperation(barRect, NSCompositingOperationSourceOver);
        return;
    }

    int const pieceCount = static_cast<int>(MIN(torrent.pieceCount, kMaxPieces));
    if (pieceCount <= 0)
    {
        torrent.previousFinishedPieces = nil;
        return;
    }

    auto piecesPercent = std::array<float, kMaxPieces>{};
    [torrent getAmountFinished:piecesPercent.data() size:pieceCount];

    NSBitmapImageRep* bitmap = self.fPiecesBitmap;

    NSIndexSet* previousFinishedIndexes = torrent.previousFinishedPieces;
    NSMutableIndexSet* finishedIndexes = [NSMutableIndexSet indexSet];

    NSColor* const pieceBgColor = NSApp.darkMode ? NSColor.controlColor : NSColor.whiteColor;

    for (int i = 0; i < pieceCount; i++)
    {
        NSColor* pieceColor;
        if (piecesPercent[i] == 1.0f)
        {
            if (previousFinishedIndexes && ![previousFinishedIndexes containsIndex:i])
            {
                pieceColor = NSColor.orangeColor;
            }
            else
            {
                pieceColor = self.fBluePieceColor;
            }
            [finishedIndexes addIndex:i];
        }
        else
        {
            pieceColor = [pieceBgColor blendedColorWithFraction:piecesPercent[i] ofColor:self.fBluePieceColor];
        }

        //it's faster to just set color instead of checking previous color
        // faster and non-broken alternative to `[bitmap setColor:pieceColor atX:i y:0]`
        unsigned char* data = bitmap.bitmapData + (i << 2);
        data[0] = pieceColor.redComponent * 255;
        data[1] = pieceColor.greenComponent * 255;
        data[2] = pieceColor.blueComponent * 255;
        data[3] = pieceColor.alphaComponent * 255;
    }

    torrent.previousFinishedPieces = finishedIndexes.count > 0 ? finishedIndexes : nil; //don't bother saving if none are complete

    //actually draw image
    [bitmap drawInRect:barRect fromRect:NSMakeRect(0.0, 0.0, pieceCount, 1.0) operation:NSCompositingOperationSourceOver
              fraction:minimal ? 0.25 : 1.0
        respectFlipped:YES
                 hints:nil];
}

@end
