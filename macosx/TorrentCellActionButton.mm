// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import "TorrentCellActionButton.h"
#import "TorrentTableView.h"
#import "Torrent.h"
#import "TorrentCell.h"

@interface TorrentCellActionButton ()
@property(nonatomic) NSImage* fImage;
@property(nonatomic) NSImage* fAlternativeImage;
@property(nonatomic, weak) IBOutlet TorrentCell* torrentCell;
@property(nonatomic, readonly) TorrentTableView* torrentTableView;
@property(nonatomic) NSUserDefaults* fDefaults;
@end

@implementation TorrentCellActionButton

- (TorrentTableView*)torrentTableView
{
    return self.torrentCell.fTorrentTableView;
}

- (void)awakeFromNib
{
    [super awakeFromNib];
    self.fDefaults = NSUserDefaults.standardUserDefaults;
    self.fImage = self.image;

    // hide image by default and show only on hover
    self.fAlternativeImage = [[NSImage alloc] init];
    self.image = self.fAlternativeImage;

    // disable button click highlighting
    [self.cell setHighlightsBy:NSNoCellMask];

    // Keep hover tracking active only within the visible portion of the button.
    NSTrackingAreaOptions const options = NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect;
    [self addTrackingArea:[[NSTrackingArea alloc] initWithRect:NSZeroRect options:options owner:self userInfo:nil]];
}

- (void)mouseEntered:(NSEvent*)event
{
    [super mouseEntered:event];

    self.image = self.fImage;

    [self.torrentTableView hoverEventBeganForView:self];
}

- (void)mouseExited:(NSEvent*)event
{
    [super mouseExited:event];

    self.image = self.fAlternativeImage;

    [self.torrentTableView hoverEventEndedForView:self];
}

- (void)mouseDown:(NSEvent*)event
{
    //when filterbar is shown, we need to remove focus otherwise action fails
    [self.window makeFirstResponder:self.torrentTableView];

    [super mouseDown:event];

    BOOL minimal = [self.fDefaults boolForKey:@"SmallView"];
    if (!minimal)
    {
        [self.torrentTableView hoverEventEndedForView:self];
    }
}

@end
