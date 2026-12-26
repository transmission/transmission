// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import "TorrentCellControlButton.h"
#import "TorrentTableView.h"
#import "Torrent.h"
#import "TorrentCell.h"
#import "NSImageAdditions.h"

@interface TorrentCellControlButton ()
@property(nonatomic) NSTrackingArea* fTrackingArea;
@property(nonatomic) NSColor* fFillColor;
@property(nonatomic, weak) IBOutlet TorrentCell* torrentCell;
@property(nonatomic, readonly) TorrentTableView* torrentTableView;
@end

@implementation TorrentCellControlButton

- (TorrentTableView*)torrentTableView
{
    return self.torrentCell.fTorrentTableView;
}

- (void)awakeFromNib
{
    [super awakeFromNib];

    self.fFillColor = NSColor.quaternaryLabelColor;
    [self updateImage];
}

- (void)resetImage
{
    self.fFillColor = NSColor.quaternaryLabelColor;
    [self updateImage];
}

- (void)mouseEntered:(NSEvent*)event
{
    [super mouseEntered:event];
    self.fFillColor = NSColor.tertiaryLabelColor;
    [self updateImage];

    [self.torrentTableView hoverEventBeganForView:self];
}

- (void)mouseExited:(NSEvent*)event
{
    [super mouseExited:event];
    self.fFillColor = NSColor.quaternaryLabelColor;
    [self updateImage];

    [self.torrentTableView hoverEventEndedForView:self];
}

- (void)mouseDown:(NSEvent*)event
{
    //when filterbar is shown, we need to remove focus otherwise action fails
    [self.window makeFirstResponder:self.torrentTableView];

    [super mouseDown:event];
    self.fFillColor = NSColor.tertiaryLabelColor;
    [self updateImage];

    [self.torrentTableView hoverEventEndedForView:self];
}

- (void)updateImage
{
    NSString* symbol;
    NSString* label;
    Torrent* torrent = [self.torrentTableView itemAtRow:[self.torrentTableView rowForView:self]];
    BOOL const resumeNow = !torrent.active && (NSApp.currentEvent.modifierFlags & NSEventModifierFlagOption);
    if (resumeNow)
    {
        symbol = @"forward";
        label = NSLocalizedString(@"Resume the transfer right away", "Torrent cell -> button info");
    }
    else if (torrent.active)
    {
        symbol = @"pause";
        label = NSLocalizedString(@"Pause the transfer", "Torrent Table -> tooltip");
    }
    else if (torrent.waitingToStart)
    {
        symbol = @"pause";
        label = NSLocalizedString(@"Stop waiting to start", "Torrent cell -> button info");
    }
    else
    {
        symbol = @"play";
        label = NSLocalizedString(@"Resume the transfer", "Torrent cell -> button info");
    }
    self.image = [NSImage tileWithSymbol:symbol size:kRowButtonSize cornerRadius:kRowButtonSize / 2 tintColor:NSColor.labelColor
                                    fill:self.fFillColor
                accessibilityDescription:label];
}

- (void)updateTrackingAreas
{
    if (self.fTrackingArea != nil)
    {
        [self removeTrackingArea:self.fTrackingArea];
    }

    NSTrackingAreaOptions opts = (NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways);
    self.fTrackingArea = [[NSTrackingArea alloc] initWithRect:self.bounds options:opts owner:self userInfo:nil];
    [self addTrackingArea:self.fTrackingArea];
}

@end
