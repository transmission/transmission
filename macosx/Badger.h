// This file Copyright © Transmission authors and contributors.
// It may be used under the MIT (SPDX: MIT) license.
// License text can be found in the licenses/ folder.

#import <Foundation/Foundation.h>

@class Torrent;

@interface Badger : NSObject

/// While `downloading`, the download rate is badged even when it is zero.
- (void)updateBadgeWithDownload:(CGFloat)downloadRate upload:(CGFloat)uploadRate downloading:(BOOL)downloading;
- (void)addCompletedTorrent:(Torrent*)torrent;
- (void)removeTorrent:(Torrent*)torrent;
- (void)clearCompleted;

@end
