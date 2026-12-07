#ifndef PART_H
#define PART_H

/*
 * Partition tables. Both kinds produce the same thing - a block device
 * per partition - so this is the whole interface.
 */
void part_scan_all(void);

#endif
