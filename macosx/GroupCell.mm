// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import "GroupCell.h"

@implementation GroupCell

- (void)setBackgroundStyle:(NSBackgroundStyle)backgroundStyle
{
    [super setBackgroundStyle:backgroundStyle];

    self.fGroupTitleField.textColor = backgroundStyle == NSBackgroundStyleEmphasized ? NSColor.alternateSelectedControlTextColor :
                                                                                       NSColor.labelColor;
}

@end
