// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import "FilterBarController.h"
#import "GroupsController.h"
#import "NSStringAdditions.h"

FilterType const FilterTypeNone = @"None";
FilterType const FilterTypeActive = @"Active";
FilterType const FilterTypeDownload = @"Download";
FilterType const FilterTypeSeed = @"Seed";
FilterType const FilterTypePause = @"Pause";
FilterType const FilterTypeError = @"Error";

FilterSearchType const FilterSearchTypeName = @"Name";
FilterSearchType const FilterSearchTypeTracker = @"Tracker";

NSInteger const kGroupFilterAllTag = -2;

static NSInteger const kGroupFilterNoneTag = -1;
static CGFloat const kRowHeight = 28.0;
static CGFloat const kGroupIconSize = 12.0;

typedef NS_ENUM(NSInteger, FilterTypeTag) {
    FilterTypeTagName = 401,
    FilterTypeTagTracker = 402,
};

/// One sidebar row: a section header, a status filter or a group filter.
@interface FilterRow : NSObject
@property(nonatomic, copy) NSString* title;
@property(nonatomic) NSImage* image;
@property(nonatomic) NSColor* tint;
@property(nonatomic, copy) FilterType filterType; // set only on status rows
@property(nonatomic) NSInteger groupIndex; // meaningful only on group rows
@property(nonatomic) BOOL isHeader;
@property(nonatomic) NSUInteger count;
@end

@implementation FilterRow
@end

@interface FilterCellView : NSTableCellView
@property(nonatomic) NSTextField* countField;
@end

@implementation FilterCellView
@end

@interface FilterBarController ()<NSTableViewDataSource, NSTableViewDelegate>

@property(nonatomic) NSTableView* fTableView;
@property(nonatomic, copy) NSArray<FilterRow*>* fStatusRows;
@property(nonatomic, copy) NSArray<FilterRow*>* fRows;
@property(nonatomic) NSCountedSet<NSNumber*>* fGroupCounts;
@property(nonatomic) BOOL fUpdatingSelection;

@end

@implementation FilterBarController

- (instancetype)init
{
    if ((self = [super initWithNibName:nil bundle:nil]))
    {
        _fStatusRows = @[
            [self statusRow:FilterTypeNone title:NSLocalizedString(@"All", "Filter Bar -> filter button") symbol:@"tray.full"
                       tint:NSColor.secondaryLabelColor],
            [self statusRow:FilterTypeActive title:NSLocalizedString(@"Active", "Filter Bar -> filter button")
                     symbol:@"arrow.up.arrow.down"
                       tint:NSColor.secondaryLabelColor],
            [self statusRow:FilterTypeDownload title:NSLocalizedString(@"Downloading", "Filter Bar -> filter button")
                     symbol:@"arrow.down.circle"
                       tint:NSColor.systemBlueColor],
            [self statusRow:FilterTypeSeed title:NSLocalizedString(@"Seeding", "Filter Bar -> filter button")
                     symbol:@"arrow.up.circle"
                       tint:NSColor.systemGreenColor],
            [self statusRow:FilterTypePause title:NSLocalizedString(@"Paused", "Filter Bar -> filter button")
                     symbol:@"pause.circle"
                       tint:NSColor.secondaryLabelColor],
            [self statusRow:FilterTypeError title:NSLocalizedString(@"Error", "Filter Bar -> filter button")
                     symbol:@"exclamationmark.triangle"
                       tint:NSColor.systemRedColor],
        ];

        NSUserDefaults* defaults = NSUserDefaults.standardUserDefaults;
        if ([self rowForFilterType:[defaults stringForKey:@"Filter"]] == nil)
        {
            [defaults setObject:FilterTypeNone forKey:@"Filter"];
        }

        [self createSearchField];

        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(updateGroups:) name:@"UpdateGroups" object:nil];
    }
    return self;
}

- (void)loadView
{
    NSTableView* tableView = [[NSTableView alloc] init];
    [tableView addTableColumn:[[NSTableColumn alloc] initWithIdentifier:@"Filter"]];
    tableView.headerView = nil;
    tableView.style = NSTableViewStyleSourceList;
    tableView.rowSizeStyle = NSTableViewRowSizeStyleCustom;
    tableView.rowHeight = kRowHeight;
    tableView.floatsGroupRows = NO;
    //one status and one group are selected together
    tableView.allowsMultipleSelection = YES;
    tableView.allowsEmptySelection = NO;
    tableView.accessibilityLabel = NSLocalizedString(@"Filter", "Filter toolbar item -> label");
    tableView.dataSource = self;
    tableView.delegate = self;
    self.fTableView = tableView;

    NSScrollView* scrollView = [[NSScrollView alloc] init];
    scrollView.documentView = tableView;
    scrollView.drawsBackground = NO;
    scrollView.hasVerticalScroller = YES;
    scrollView.autohidesScrollers = YES;
    self.view = scrollView;

    [self reloadRows];
}

- (void)switchFilter:(BOOL)right
{
    NSUInteger const count = self.fStatusRows.count;
    FilterRow* current = [self rowForFilterType:[NSUserDefaults.standardUserDefaults stringForKey:@"Filter"]];
    NSUInteger const index = [self.fStatusRows indexOfObject:current ?: self.fStatusRows[0]];

    [self applyFilterType:self.fStatusRows[(index + (right ? 1 : count - 1)) % count].filterType
                    group:[NSUserDefaults.standardUserDefaults integerForKey:@"FilterGroup"]];
}

- (void)setSearchText:(id)sender
{
    [NSUserDefaults.standardUserDefaults setObject:self.searchField.stringValue forKey:@"FilterSearchString"];
    [NSNotificationCenter.defaultCenter postNotificationName:@"ApplyFilter" object:nil];
}

- (BOOL)isFocused
{
    NSText* editor = self.searchField.currentEditor;
    return editor != nil && self.searchField.window.firstResponder == editor;
}

- (void)setSearchType:(id)sender
{
    BOOL const tracker = [sender tag] == FilterTypeTagTracker;
    [NSUserDefaults.standardUserDefaults setObject:tracker ? FilterSearchTypeTracker : FilterSearchTypeName forKey:@"FilterSearchType"];
    self.searchField.placeholderString = [self placeholderForTracker:tracker];

    [NSNotificationCenter.defaultCenter postNotificationName:@"ApplyFilter" object:nil];
}

- (void)reset
{
    self.searchField.stringValue = @"";
    [NSUserDefaults.standardUserDefaults setObject:@"" forKey:@"FilterSearchString"];

    [self resetFilters];
}

- (void)resetFilters
{
    [self applyFilterType:FilterTypeNone group:kGroupFilterAllTag];
}

- (NSArray<NSString*>*)searchStrings
{
    return [self.searchField.stringValue nonEmptyComponentsSeparatedByCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
}

- (void)setCountAll:(NSUInteger)all
             active:(NSUInteger)active
        downloading:(NSUInteger)downloading
            seeding:(NSUInteger)seeding
             paused:(NSUInteger)paused
              error:(NSUInteger)error
             groups:(NSCountedSet<NSNumber*>*)groups
{
    NSUInteger const counts[] = { all, active, downloading, seeding, paused, error };
    for (NSUInteger i = 0; i < self.fStatusRows.count; ++i)
    {
        self.fStatusRows[i].count = counts[i];
    }
    self.fGroupCounts = groups;

    [self updateCounts];
}

- (BOOL)validateMenuItem:(NSMenuItem*)menuItem
{
    if (menuItem.action == @selector(setSearchType:))
    {
        BOOL const tracker = [[NSUserDefaults.standardUserDefaults stringForKey:@"FilterSearchType"] isEqualToString:FilterSearchTypeTracker];
        menuItem.state = tracker == (menuItem.tag == FilterTypeTagTracker) ? NSControlStateValueOn : NSControlStateValueOff;
    }

    return YES;
}

#pragma mark - NSTableView

- (NSInteger)numberOfRowsInTableView:(NSTableView*)tableView
{
    return self.fRows.count;
}

- (BOOL)tableView:(NSTableView*)tableView isGroupRow:(NSInteger)row
{
    return self.fRows[row].isHeader;
}

- (NSView*)tableView:(NSTableView*)tableView viewForTableColumn:(NSTableColumn*)tableColumn row:(NSInteger)rowIndex
{
    FilterRow* row = self.fRows[rowIndex];
    NSUserInterfaceItemIdentifier const identifier = row.isHeader ? @"Header" : @"Filter";

    FilterCellView* cell = [tableView makeViewWithIdentifier:identifier owner:self] ?:
        [self createCellWithIdentifier:identifier isHeader:row.isHeader];
    cell.textField.stringValue = row.title;
    cell.imageView.image = row.image;
    cell.imageView.contentTintColor = row.tint;
    [self updateCountInCell:cell forRow:row];

    return cell;
}

- (NSIndexSet*)tableView:(NSTableView*)tableView selectionIndexesForProposedSelection:(NSIndexSet*)proposed
{
    //the row being chosen replaces only the selected row of its own section
    NSMutableIndexSet* added = [proposed mutableCopy];
    [added removeIndexes:tableView.selectedRowIndexes];

    __block FilterRow* chosen = nil;
    [added enumerateIndexesUsingBlock:^(NSUInteger index, BOOL* stop) {
        if (!self.fRows[index].isHeader)
        {
            chosen = self.fRows[index];
            *stop = YES;
        }
    }];

    NSUserDefaults* defaults = NSUserDefaults.standardUserDefaults;
    return [self selectionForFilterType:chosen.filterType ?: [defaults stringForKey:@"Filter"]
                                  group:chosen && !chosen.filterType ? chosen.groupIndex : [defaults integerForKey:@"FilterGroup"]];
}

- (void)tableViewSelectionDidChange:(NSNotification*)notification
{
    if (self.fUpdatingSelection)
    {
        return;
    }

    __block FilterType filterType = FilterTypeNone;
    __block NSInteger group = kGroupFilterAllTag;
    [self.fTableView.selectedRowIndexes enumerateIndexesUsingBlock:^(NSUInteger index, BOOL* /*stop*/) {
        FilterRow* row = self.fRows[index];
        if (row.filterType)
        {
            filterType = row.filterType;
        }
        else
        {
            group = row.groupIndex;
        }
    }];

    [self applyFilterType:filterType group:group];
}

#pragma mark - Private

- (FilterRow*)statusRow:(FilterType)filterType title:(NSString*)title symbol:(NSString*)symbol tint:(NSColor*)tint
{
    FilterRow* row = [[FilterRow alloc] init];
    row.filterType = filterType;
    row.title = title;
    row.image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:nil];
    row.tint = tint;
    return row;
}

- (FilterRow*)groupRow:(NSInteger)groupIndex title:(NSString*)title image:(NSImage*)image
{
    FilterRow* row = [[FilterRow alloc] init];
    row.groupIndex = groupIndex;
    row.title = title;
    row.image = image;
    row.tint = NSColor.secondaryLabelColor;
    return row;
}

- (FilterRow*)headerRow:(NSString*)title
{
    FilterRow* row = [[FilterRow alloc] init];
    row.title = title;
    row.isHeader = YES;
    return row;
}

- (FilterRow*)rowForFilterType:(NSString*)filterType
{
    for (FilterRow* row in self.fStatusRows)
    {
        if ([row.filterType isEqualToString:filterType])
        {
            return row;
        }
    }
    return nil;
}

- (NSString*)placeholderForTracker:(BOOL)tracker
{
    return tracker ? NSLocalizedString(@"Search by tracker", "Search field -> placeholder") :
                     NSLocalizedString(@"Search by name", "Search field -> placeholder");
}

- (void)createSearchField
{
    NSUserDefaults* defaults = NSUserDefaults.standardUserDefaults;

    NSMenu* menu = [[NSMenu alloc] init];
    NSMenuItem* nameItem = [menu addItemWithTitle:NSLocalizedString(@"Name", "Filter Bar -> filter menu")
                                           action:@selector(setSearchType:)
                                    keyEquivalent:@""];
    nameItem.tag = FilterTypeTagName;
    nameItem.target = self;
    NSMenuItem* trackerItem = [menu addItemWithTitle:NSLocalizedString(@"Tracker", "Filter Bar -> filter menu")
                                              action:@selector(setSearchType:)
                                       keyEquivalent:@""];
    trackerItem.tag = FilterTypeTagTracker;
    trackerItem.target = self;

    BOOL const tracker = [[defaults stringForKey:@"FilterSearchType"] isEqualToString:FilterSearchTypeTracker];

    _searchField = [[NSSearchField alloc] init];
    _searchField.searchMenuTemplate = menu;
    _searchField.placeholderString = [self placeholderForTracker:tracker];
    _searchField.stringValue = [defaults stringForKey:@"FilterSearchString"] ?: @"";
    _searchField.target = self;
    _searchField.action = @selector(setSearchText:);
}

- (FilterCellView*)createCellWithIdentifier:(NSUserInterfaceItemIdentifier)identifier isHeader:(BOOL)isHeader
{
    FilterCellView* cell = [[FilterCellView alloc] init];
    cell.identifier = identifier;

    NSTextField* textField = [NSTextField labelWithString:@""];
    textField.translatesAutoresizingMaskIntoConstraints = NO;
    textField.lineBreakMode = NSLineBreakByTruncatingTail;
    [textField setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                        forOrientation:NSLayoutConstraintOrientationHorizontal];
    [cell addSubview:textField];
    cell.textField = textField;
    [textField.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor].active = YES;

    if (isHeader)
    {
        [NSLayoutConstraint activateConstraints:@[
            [textField.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:2.0],
            [textField.trailingAnchor constraintLessThanOrEqualToAnchor:cell.trailingAnchor],
        ]];
        return cell;
    }

    NSImageView* imageView = [[NSImageView alloc] init];
    imageView.translatesAutoresizingMaskIntoConstraints = NO;
    [cell addSubview:imageView];
    cell.imageView = imageView;

    NSTextField* countField = [NSTextField labelWithString:@""];
    countField.translatesAutoresizingMaskIntoConstraints = NO;
    countField.font = [NSFont monospacedDigitSystemFontOfSize:NSFont.smallSystemFontSize weight:NSFontWeightRegular];
    countField.textColor = NSColor.secondaryLabelColor;
    [cell addSubview:countField];
    cell.countField = countField;

    [NSLayoutConstraint activateConstraints:@[
        [imageView.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:2.0],
        [imageView.widthAnchor constraintEqualToConstant:20.0],
        [imageView.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
        [textField.leadingAnchor constraintEqualToAnchor:imageView.trailingAnchor constant:6.0],
        [countField.leadingAnchor constraintGreaterThanOrEqualToAnchor:textField.trailingAnchor constant:6.0],
        [countField.trailingAnchor constraintEqualToAnchor:cell.trailingAnchor constant:-2.0],
        [countField.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
    ]];
    return cell;
}

- (void)reloadRows
{
    NSMutableArray<FilterRow*>* rows = [NSMutableArray array];
    [rows addObject:[self headerRow:NSLocalizedString(@"Status", "Sidebar -> section title")]];
    [rows addObjectsFromArray:self.fStatusRows];

    GroupsController* groups = GroupsController.groups;
    [rows addObject:[self headerRow:NSLocalizedString(@"Groups", "Sidebar -> section title")]];
    [rows addObject:[self groupRow:kGroupFilterAllTag title:NSLocalizedString(@"All Groups", "Filter Bar -> group filter menu")
                             image:[NSImage imageWithSystemSymbolName:@"square.stack" accessibilityDescription:nil]]];
    [rows addObject:[self groupRow:kGroupFilterNoneTag title:NSLocalizedString(@"No Group", "Group table row")
                             image:[NSImage imageWithSystemSymbolName:@"circle.dashed" accessibilityDescription:nil]]];
    for (NSInteger i = 0; i < groups.numberOfGroups; ++i)
    {
        NSInteger const index = [groups indexForRow:i];
        NSImage* image = [[groups imageForIndex:index] copy];
        image.size = NSMakeSize(kGroupIconSize, kGroupIconSize);
        [rows addObject:[self groupRow:index title:[groups nameForIndex:index] image:image]];
    }
    self.fRows = rows;

    self.fUpdatingSelection = YES;
    [self.fTableView reloadData];
    self.fUpdatingSelection = NO;

    [self updateSelection];
    [self updateCounts];
}

- (NSIndexSet*)selectionForFilterType:(NSString*)filterType group:(NSInteger)group
{
    return [self.fRows indexesOfObjectsPassingTest:^BOOL(FilterRow* row, NSUInteger /*index*/, BOOL* /*stop*/) {
        return !row.isHeader && (row.filterType ? [row.filterType isEqualToString:filterType] : row.groupIndex == group);
    }];
}

- (void)updateSelection
{
    NSUserDefaults* defaults = NSUserDefaults.standardUserDefaults;

    self.fUpdatingSelection = YES;
    [self.fTableView selectRowIndexes:[self selectionForFilterType:[defaults stringForKey:@"Filter"]
                                                             group:[defaults integerForKey:@"FilterGroup"]]
                 byExtendingSelection:NO];
    self.fUpdatingSelection = NO;
}

- (void)applyFilterType:(FilterType)filterType group:(NSInteger)group
{
    [NSUserDefaults.standardUserDefaults setObject:filterType forKey:@"Filter"];
    [NSUserDefaults.standardUserDefaults setInteger:group forKey:@"FilterGroup"];
    [self updateSelection];

    [NSNotificationCenter.defaultCenter postNotificationName:@"ApplyFilter" object:nil];
}

- (void)updateCounts
{
    for (NSUInteger i = 0; i < self.fRows.count; ++i)
    {
        FilterRow* row = self.fRows[i];
        if (!row.isHeader && !row.filterType)
        {
            row.count = row.groupIndex == kGroupFilterAllTag ? self.fStatusRows[0].count :
                                                               [self.fGroupCounts countForObject:@(row.groupIndex)];
        }

        FilterCellView* cell = [self.fTableView viewAtColumn:0 row:i makeIfNecessary:NO];
        [self updateCountInCell:cell forRow:row];
    }
}

- (void)updateCountInCell:(FilterCellView*)cell forRow:(FilterRow*)row
{
    cell.countField.stringValue = [NSString localizedStringWithFormat:@"%lu", row.count];
}

- (void)updateGroups:(NSNotification*)notification
{
    if (self.viewLoaded)
    {
        [self reloadRows];
    }
}

@end
