// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import "InfoTextField.h"
#import "Utils.h"

@implementation InfoTextField

- (void)awakeFromNib
{
    [super awakeFromNib];

    NSString* placeholder = self.placeholderString;
    if (placeholder.length > 0)
    {
        self.placeholderAttributedString = [[NSAttributedString alloc] initWithString:placeholder attributes:@{
            NSForegroundColorAttributeName : secondaryLabelColorForSmallText(),
            NSFontAttributeName : self.font ?: [NSFont systemFontOfSize:NSFont.smallSystemFontSize]
        }];
    }
}

- (void)setStringValue:(NSString*)string
{
    super.stringValue = string;

    self.selectable = ![self.stringValue isEqualToString:@""];
}

- (void)setObjectValue:(id<NSCopying>)object
{
    super.objectValue = object;

    self.selectable = ![self.stringValue isEqualToString:@""];
}

@end
