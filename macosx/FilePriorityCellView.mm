// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import "FilePriorityCellView.h"
#import "FileListNode.h"
#import "NSImageAdditions.h"
#import "Torrent.h"
#import "Utils.h"

static CGFloat const kImageOverlap = 1.0;

@interface FilePriorityCellView ()
@property(nonatomic, weak) NSSegmentedControl* segmentedControl;
@property(nonatomic, weak) NSView* iconsContainerView;
@property(nonatomic, strong) NSStackView* stackView;
@property(nonatomic, strong) NSImageView* lowPriorityView;
@property(nonatomic, strong) NSImageView* mediumPriorityView;
@property(nonatomic, strong) NSImageView* highPriorityView;
@property(nonatomic, strong) NSTrackingArea* trackingArea;
@end

@implementation FilePriorityCellView

- (instancetype)initWithFrame:(NSRect)frameRect
{
    if ((self = [super initWithFrame:frameRect]))
    {
        // Create segmented control for hover state
        NSSegmentedControl* segmentedControl = [[NSSegmentedControl alloc] initWithFrame:NSZeroRect];
        segmentedControl.translatesAutoresizingMaskIntoConstraints = NO;
        segmentedControl.trackingMode = NSSegmentSwitchTrackingSelectAny;
        segmentedControl.controlSize = NSControlSizeMini;
        segmentedControl.segmentCount = 3;

        for (NSInteger i = 0; i < segmentedControl.segmentCount; i++)
        {
            [segmentedControl setLabel:@"" forSegment:i];
            [segmentedControl setWidth:9.0f forSegment:i];
        }

        NSArray* images = @[ @"PriorityControlLow", @"PriorityControlNormal", @"PriorityControlHigh" ];
        NSArray* labels = @[
            NSLocalizedString(@"Low Priority", "files tab -> tooltip"),
            NSLocalizedString(@"Normal Priority", "files tab -> tooltip"),
            NSLocalizedString(@"High Priority", "files tab -> tooltip"),
        ];
        for (NSInteger i = 0; i < segmentedControl.segmentCount; ++i)
        {
            NSImage* image = [[NSImage imageNamed:images[i]] copy];
            image.accessibilityDescription = labels[i];
            [segmentedControl setImage:image forSegment:i];
        }

        segmentedControl.target = self;
        segmentedControl.action = @selector(segmentedControlClicked:);
        segmentedControl.hidden = YES;

        [self addSubview:segmentedControl];
        _segmentedControl = segmentedControl;

        // Create container view for priority icons
        NSView* iconsContainerView = [[NSView alloc] initWithFrame:NSZeroRect];
        iconsContainerView.translatesAutoresizingMaskIntoConstraints = NO;
        [self addSubview:iconsContainerView];
        _iconsContainerView = iconsContainerView;
        iconsContainerView.accessibilityElement = YES;
        iconsContainerView.accessibilityRole = NSAccessibilityStaticTextRole;
        iconsContainerView.accessibilityChildren = @[];

        // Setup constraints
        [NSLayoutConstraint activateConstraints:@[
            [segmentedControl.centerXAnchor constraintEqualToAnchor:self.centerXAnchor],
            [segmentedControl.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],

            [iconsContainerView.centerXAnchor constraintEqualToAnchor:self.centerXAnchor],
            [iconsContainerView.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [iconsContainerView.widthAnchor constraintLessThanOrEqualToAnchor:self.widthAnchor],
            [iconsContainerView.heightAnchor constraintLessThanOrEqualToAnchor:self.heightAnchor],
        ]];

        [self updateIconsContainerView];

        _hovered = NO;
    }
    return self;
}

- (void)updateIconsContainerView
{
    NSImage* lowPriority = [NSImage imageNamed:@"PriorityLowTemplate"];
    NSImage* mediumPriority = [NSImage imageNamed:@"PriorityNormalTemplate"];
    NSImage* highPriority = [NSImage imageNamed:@"PriorityHighTemplate"];

    NSImageView* lowPriorityView = [[NSImageView alloc] init];
    lowPriorityView.image = lowPriority;
    NSImageView* mediumPriorityView = [[NSImageView alloc] init];
    mediumPriorityView.image = mediumPriority;
    NSImageView* highPriorityView = [[NSImageView alloc] init];
    highPriorityView.image = highPriority;

    NSStackView* stackView = [[NSStackView alloc] init];
    stackView.spacing = -kImageOverlap;

    [stackView addArrangedSubview:lowPriorityView];
    [stackView addArrangedSubview:mediumPriorityView];
    [stackView addArrangedSubview:highPriorityView];

    self.stackView = stackView;
    self.lowPriorityView = lowPriorityView;
    self.mediumPriorityView = mediumPriorityView;
    self.highPriorityView = highPriorityView;

    [self.iconsContainerView addSubview:stackView];

    __auto_type view = stackView;
    __auto_type superview = stackView.superview;
    view.translatesAutoresizingMaskIntoConstraints = NO;

    CGFloat height = lowPriority.size.height;

    [NSLayoutConstraint activateConstraints:@[
        [view.leadingAnchor constraintEqualToAnchor:superview.leadingAnchor],
        [view.trailingAnchor constraintEqualToAnchor:superview.trailingAnchor],
        [view.topAnchor constraintEqualToAnchor:superview.topAnchor],
        [view.bottomAnchor constraintEqualToAnchor:superview.bottomAnchor],
        [view.heightAnchor constraintEqualToConstant:height]
    ]];
}

- (void)prepareForReuse
{
    [super prepareForReuse];
    self.node = nil;
}

- (void)setNode:(FileListNode*)node
{
    if (_node != node)
    {
        self.iconsContainerView.accessibilityCustomActions = nil;
    }
    _node = node;
    [self updateDisplay];
}

- (void)setHovered:(BOOL)hovered
{
    _hovered = hovered;

    [self updateDisplay];
}

- (void)updateDisplay
{
    if (!self.node)
    {
        self.segmentedControl.hidden = YES;
        self.iconsContainerView.hidden = YES;
        self.iconsContainerView.accessibilityCustomActions = nil;
        return;
    }

    FileListNode* node = self.node;
    Torrent* torrent = node.torrent;
    NSSet* priorities = [torrent filePrioritiesForIndexes:node.indexes];

    NSUInteger const count = priorities.count;
    if (self.hovered && count > 0)
    {
        // Show segmented control
        self.segmentedControl.hidden = NO;
        self.iconsContainerView.hidden = YES;

        [self.segmentedControl setSelected:[priorities containsObject:@(TR_PRI_LOW)] forSegment:0];
        [self.segmentedControl setSelected:[priorities containsObject:@(TR_PRI_NORMAL)] forSegment:1];
        [self.segmentedControl setSelected:[priorities containsObject:@(TR_PRI_HIGH)] forSegment:2];
    }
    else
    {
        // Show static priority icons
        self.segmentedControl.hidden = YES;
        self.iconsContainerView.hidden = NO;

        [self updatePriorityIcons:priorities];
    }

    // Update tooltip
    [self updateTooltip:priorities];
    NSString* label = [NSString
        localizedStringWithFormat:NSLocalizedString(@"Priority for %@", "Files -> priority, file or folder name"), node.name];
    self.segmentedControl.cell.accessibilityLabel = label;
    self.iconsContainerView.accessibilityLabel = label;
    self.iconsContainerView.accessibilityHelp = node.path.length > 0 ? node.path : nil;
    self.segmentedControl.cell.accessibilityHelp = self.iconsContainerView.accessibilityHelp;
    self.iconsContainerView.accessibilityEnabled = count > 0;
    self.iconsContainerView.accessibilityValue = self.toolTip;
    if (count == 0 || self.hovered)
    {
        self.iconsContainerView.accessibilityCustomActions = nil;
    }
    else if (!self.iconsContainerView.accessibilityCustomActions.count)
    {
        // Expose the same choices without requiring a pointer to reveal the segmented control.
        __weak FilePriorityCellView* weakSelf = self;
        __weak FileListNode* weakNode = node;
        NSMutableArray* actions = [NSMutableArray array];
        for (NSInteger i = 0; i < self.segmentedControl.segmentCount; ++i)
        {
            NSString* name = [self.segmentedControl imageForSegment:i].accessibilityDescription;
            [actions addObject:[[NSAccessibilityCustomAction alloc] initWithName:name handler:^BOOL {
                         FilePriorityCellView* cell = weakSelf;
                         FileListNode* file = weakNode;
                         if (!file || cell.node != file || cell.iconsContainerView.hidden)
                         {
                             return NO;
                         }
                         return [cell setPriorityForSegment:i];
                     }]];
        }
        self.iconsContainerView.accessibilityCustomActions = actions;
    }
}

- (void)updatePriorityIcons:(NSSet*)priorities
{
    NSUInteger const count = priorities.count;
    if (count == 0)
    {
        self.lowPriorityView.hidden = YES;
        self.mediumPriorityView.hidden = NO;
        self.highPriorityView.hidden = YES;
    }
    else
    {
        self.lowPriorityView.hidden = [priorities containsObject:@(TR_PRI_LOW)] == NO;
        self.mediumPriorityView.hidden = [priorities containsObject:@(TR_PRI_NORMAL)] == NO;
        self.highPriorityView.hidden = [priorities containsObject:@(TR_PRI_HIGH)] == NO;
    }
}

- (void)segmentedControlClicked:(NSSegmentedControl*)sender
{
    NSInteger segment = sender.selectedSegment;
    if (segment == -1)
    {
        return;
    }

    [self setPriorityForSegment:segment];
}

- (BOOL)setPriorityForSegment:(NSInteger)segment
{
    tr_priority_t priority;
    switch (segment)
    {
    case 0:
        priority = TR_PRI_LOW;
        break;
    case 1:
        priority = TR_PRI_NORMAL;
        break;
    case 2:
        priority = TR_PRI_HIGH;
        break;
    default:
        NSAssert1(NO, @"Unknown segment: %ld", segment);
        return NO;
    }

    FileListNode* node = self.node;
    Torrent* torrent = node.torrent;
    if (!isCurrentOutlineItem(self, node) || [torrent filePrioritiesForIndexes:node.indexes].count == 0)
    {
        return NO;
    }

    NSString* oldValue = self.toolTip;
    [torrent setFilePriority:priority forIndexes:node.indexes];
    [self updateDisplay];
    if (!self.iconsContainerView.hidden && ![oldValue isEqualToString:self.toolTip])
    {
        NSAccessibilityPostNotification(self.iconsContainerView, NSAccessibilityValueChangedNotification);
    }
    [NSNotificationCenter.defaultCenter postNotificationName:@"UpdateUI" object:nil];
    return YES;
}

- (void)setBackgroundStyle:(NSBackgroundStyle)backgroundStyle
{
    [super setBackgroundStyle:backgroundStyle];

    NSColor* priorityColor = backgroundStyle == NSBackgroundStyleEmphasized ? NSColor.alternateSelectedControlTextColor :
                                                                              NSColor.labelColor;
    self.lowPriorityView.contentTintColor = priorityColor;
    self.mediumPriorityView.contentTintColor = priorityColor;
    self.highPriorityView.contentTintColor = priorityColor;
}

- (void)updateTrackingAreas
{
    [super updateTrackingAreas];

    if (self.trackingArea)
    {
        [self removeTrackingArea:self.trackingArea];
    }

    NSTrackingAreaOptions options = NSTrackingMouseEnteredAndExited | NSTrackingActiveInActiveApp;

    // Check if mouse is currently inside the bounds
    NSPoint mouseLocation = [self.window mouseLocationOutsideOfEventStream];
    NSPoint localPoint = [self convertPoint:mouseLocation fromView:nil];
    if (NSPointInRect(localPoint, self.bounds))
    {
        options |= NSTrackingAssumeInside;
        if (!self.hovered)
        {
            self.hovered = YES;
        }
    }
    else
    {
        // Mouse is not inside, reset hovered state
        if (self.hovered)
        {
            self.hovered = NO;
        }
    }

    self.trackingArea = [[NSTrackingArea alloc] initWithRect:self.bounds options:options owner:self userInfo:nil];
    [self addTrackingArea:self.trackingArea];
}

- (void)mouseEntered:(NSEvent*)event
{
    self.hovered = YES;
}

- (void)mouseExited:(NSEvent*)event
{
    self.hovered = NO;
}

- (void)updateTooltip:(NSSet*)priorities
{
    if (!self.node)
    {
        return;
    }

    NSString* tooltip = nil;
    switch (priorities.count)
    {
    case 0:
        tooltip = NSLocalizedString(@"Priority Not Available", "files tab -> tooltip");
        break;
    case 1:
        switch ([[priorities anyObject] intValue])
        {
        case TR_PRI_LOW:
            tooltip = NSLocalizedString(@"Low Priority", "files tab -> tooltip");
            break;
        case TR_PRI_HIGH:
            tooltip = NSLocalizedString(@"High Priority", "files tab -> tooltip");
            break;
        case TR_PRI_NORMAL:
            tooltip = NSLocalizedString(@"Normal Priority", "files tab -> tooltip");
            break;
        }
        break;
    default:
        tooltip = NSLocalizedString(@"Multiple Priorities", "files tab -> tooltip");
        break;
    }
    self.toolTip = tooltip;
}

@end
