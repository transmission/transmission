// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import <AppKit/AppKit.h>

typedef NSString* FilterType NS_TYPED_EXTENSIBLE_ENUM;

extern FilterType const FilterTypeNone;
extern FilterType const FilterTypeActive;
extern FilterType const FilterTypeDownload;
extern FilterType const FilterTypeSeed;
extern FilterType const FilterTypePause;
extern FilterType const FilterTypeError;

typedef NSString* FilterSearchType NS_TYPED_EXTENSIBLE_ENUM;

extern FilterSearchType const FilterSearchTypeName;
extern FilterSearchType const FilterSearchTypeTracker;

extern NSInteger const kGroupFilterAllTag;

/// The main window's sidebar: filters transfers by status and by group. Also owns the toolbar's search field.
@interface FilterBarController : NSViewController<NSMenuItemValidation>

@property(nonatomic, readonly) NSArray<NSString*>* searchStrings;
@property(nonatomic, readonly) NSSearchField* searchField;

- (void)switchFilter:(BOOL)right;
/// Shows every status and group, leaving the search as it is.
- (void)resetFilters;
/// Also clears the search.
- (void)reset;
- (BOOL)isFocused;

- (void)setCountAll:(NSUInteger)all
             active:(NSUInteger)active
        downloading:(NSUInteger)downloading
            seeding:(NSUInteger)seeding
             paused:(NSUInteger)paused
              error:(NSUInteger)error
             groups:(NSCountedSet<NSNumber*>*)groups;

@end
