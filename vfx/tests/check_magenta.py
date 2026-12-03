import sys

from compare_png import read_png


def main():
    if len(sys.argv) != 3:
        print('usage: check_magenta.py image min_pixels')
        return 2
    width, height, channels, rows = read_png(sys.argv[1])
    minimum = int(sys.argv[2])
    count = 0
    for row in rows:
        for x in range(width):
            offset = x * channels
            red = row[offset]
            green = row[offset + 1]
            blue = row[offset + 2]
            if red > 80 and blue > 80 and red > green + 20 and blue > green + 20:
                count += 1
    if count < minimum:
        print(f'magenta pixels: {count} < {minimum}')
        return 1
    print(f'magenta pixels: {count}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
