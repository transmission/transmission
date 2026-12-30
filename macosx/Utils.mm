// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#include <cmath>

#import "Utils.h"

NSColor* secondaryLabelColorForSmallText()
{
    // The standard secondary color can fall below 4.5:1 for small labels on light backgrounds.
    static NSColor* const color = [NSColor colorWithName:nil dynamicProvider:^NSColor*(NSAppearance* appearance) {
        NSAppearanceName const match = [appearance bestMatchFromAppearancesWithNames:@[
            NSAppearanceNameAqua,
            NSAppearanceNameDarkAqua,
            NSAppearanceNameAccessibilityHighContrastAqua,
            NSAppearanceNameAccessibilityHighContrastDarkAqua
        ]];
        if ([match isEqualToString:NSAppearanceNameAccessibilityHighContrastAqua] ||
            [match isEqualToString:NSAppearanceNameAccessibilityHighContrastDarkAqua])
        {
            return NSColor.labelColor;
        }
        return [NSColor.labelColor colorWithAlphaComponent:0.7];
    }];
    return color;
}

bool isCurrentOutlineItem(NSView* view, id item)
{
    NSView* document = view.enclosingScrollView.documentView;
    if (!item || ![document isKindOfClass:NSOutlineView.class])
    {
        return false;
    }

    NSOutlineView* outline = (NSOutlineView*)document;
    NSInteger const row = [outline rowForView:view];
    return row >= 0 && row < outline.numberOfRows && [outline itemAtRow:row] == item;
}

bool isSpeedEqual(CGFloat old_speed, CGFloat new_speed)
{
    static CGFloat constexpr kSpeedCompareEps = 0.1 / 2;
    return std::abs(new_speed - old_speed) < kSpeedCompareEps;
}

bool isRatioEqual(CGFloat old_ratio, CGFloat new_ratio)
{
    static CGFloat constexpr kRatioCompareEps = 0.01 / 2;
    return std::abs(new_ratio - old_ratio) < kRatioCompareEps;
}
