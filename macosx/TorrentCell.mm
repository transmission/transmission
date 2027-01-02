// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import "TorrentCell.h"
#import "ProgressBarView.h"
#import "ProgressGradients.h"
#import "Torrent.h"
#import "NSImageAdditions.h"

// The compact row swaps the status for buttons on hover.
// Supply a stable summary and resolve the available actions only on request.
@interface CompactTorrentTitleCell : NSTextFieldCell
@property(nonatomic, weak) TorrentCell* torrentCell;
@end

@implementation CompactTorrentTitleCell

- (NSString*)accessibilityValue
{
    Torrent* torrent = self.torrentCell.objectValue;
    if (![torrent isKindOfClass:Torrent.class])
    {
        return [super accessibilityValue];
    }

    return [@[ torrent.name, torrent.progressString, torrent.statusString ] componentsJoinedByString:@", "];
}

- (NSArray<NSAccessibilityCustomAction*>*)accessibilityCustomActions
{
    TorrentCell* cell = self.torrentCell;
    return [cell.fTorrentTableView accessibilityActionsForTorrentCell:cell];
}

@end

@implementation TorrentCell

- (void)awakeFromNib
{
    [super awakeFromNib];

    CompactTorrentTitleCell* title = self.fTorrentTitleField.cell;
    if ([title isKindOfClass:CompactTorrentTitleCell.class])
    {
        title.torrentCell = self;
        self.fTorrentStatusField.cell.accessibilityElement = NO;
    }
}

- (void)drawRect:(NSRect)dirtyRect
{
    if (self.fTorrentTableView)
    {
        Torrent* torrent = (Torrent*)self.objectValue;

        // draw progress bar
        NSRect barRect = self.fTorrentProgressBarView.frame;
        [ProgressBarView.sharedInstance drawBarInRect:barRect forTableView:self.fTorrentTableView withTorrent:torrent];

        // set priority icon
        if (torrent.priority != TR_PRI_NORMAL)
        {
            NSColor* priorityColor = self.backgroundStyle == NSBackgroundStyleEmphasized ? NSColor.alternateSelectedControlTextColor :
                                                                                           NSColor.labelColor;
            NSImage* priorityImage = [[NSImage imageNamed:(torrent.priority == TR_PRI_HIGH ? @"PriorityHighTemplate" : @"PriorityLowTemplate")]
                imageWithColor:priorityColor];

            priorityImage.accessibilityDescription = self.fTorrentPriorityView.cell.accessibilityLabel;
            self.fTorrentPriorityView.image = priorityImage;

            [self.fStackView setVisibilityPriority:NSStackViewVisibilityPriorityMustHold forView:self.fTorrentPriorityView];
        }
        else
        {
            [self.fStackView setVisibilityPriority:NSStackViewVisibilityPriorityNotVisible forView:self.fTorrentPriorityView];
        }
    }

    [super drawRect:dirtyRect];
}

// otherwise progress bar is inverted
- (BOOL)isFlipped
{
    return YES;
}

@end
