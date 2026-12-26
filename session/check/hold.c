// Another program that holds a file open on Windows, as a virus scanner may: nobody can rename, replace or remove it
// meanwhile. `hold <folder> <old|new> <seconds>` waits for `<folder>/ready` and says with `<folder>/held` that it is on.
//   old: an empty file that has the name of the wanted one.
//   new: the new file that is to get that name, as soon as it is there. It changes an attribute of it too, as scanners do.
//   look: nothing. It only looks at the new files that come, which should be one.
// Then it says how many new files it saw, and whether the last of them is the one that got the name.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static HANDLE open_it(const char *path, DWORD how) {
  return CreateFileA(path, GENERIC_READ | (how == CREATE_ALWAYS ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, how, 0, NULL);
}

static unsigned long long number_of(const char *path) {
  BY_HANDLE_FILE_INFORMATION about;
  HANDLE h = CreateFileA(path, FILE_READ_ATTRIBUTES, 7, NULL, OPEN_EXISTING, 0, NULL);
  if (h == INVALID_HANDLE_VALUE) return 0;
  BOOL ok = GetFileInformationByHandle(h, &about);
  CloseHandle(h);
  return ok ? (unsigned long long)about.nFileIndexHigh << 32 | about.nFileIndexLow : 0;
}

static int find_new(const char *dir, const char *find, char *path, size_t size) {
  WIN32_FIND_DATAA found;
  HANDLE f = FindFirstFileA(find, &found);
  if (f == INVALID_HANDLE_VALUE) return 0;
  FindClose(f);
  snprintf(path, size, "%s\\to\\t\\%s", dir, found.cFileName);
  return 1;
}

int main(int argc, char **argv) {
  char ready[600], held[600], name[600], find[600], two[600];
  if (argc < 4) return 2;
  int old = argv[2][0] == 'o', look = argv[2][0] == 'l', files = 0;
  unsigned long long last = 0, now;
  snprintf(ready, sizeof ready, "%s\\ready", argv[1]);
  snprintf(held, sizeof held, "%s\\held", argv[1]);
  snprintf(two, sizeof two, "%s\\to\\t\\two", argv[1]);
  snprintf(find, sizeof find, "%s\\to\\t\\.*.parts.*", argv[1]);
  while (GetFileAttributesA(ready) == INVALID_FILE_ATTRIBUTES) Sleep(1);
  HANDLE h = old ? open_it(two, CREATE_ALWAYS) : INVALID_HANDLE_VALUE;
  CloseHandle(CreateFileA(held, GENERIC_WRITE, 7, NULL, CREATE_ALWAYS, 0, NULL));
  DWORD end = GetTickCount() + 20000;
  while (!look && h == INVALID_HANDLE_VALUE && GetTickCount() < end) {
    if (find_new(argv[1], find, name, sizeof name)) h = open_it(name, OPEN_EXISTING);
  }
  if (h != INVALID_HANDLE_VALUE) {
    if (!old && (last = number_of(name))) files = 1;
    if (!old) SetFileAttributesA(name, FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED);
    printf("held it\n");
    Sleep(1000 * atoi(argv[3]));
  } else if (!look) printf("held nothing\n");
  CloseHandle(h);
  if (!look) DeleteFileA(held);
  // An empty file that was held under the name is no new one.
  while (GetTickCount() < end + 20000) {
    if (find_new(argv[1], find, name, sizeof name) && (now = number_of(name)) && now != last) { last = now; files++; }
    WIN32_FILE_ATTRIBUTE_DATA about;
    if (GetFileAttributesExA(two, GetFileExInfoStandard, &about) && about.nFileSizeLow) break;
  }
  if (look) DeleteFileA(held);
  printf("new files %d, the last one got the name: %s\n", files, last && number_of(two) == last ? "yes" : "no");
  return 0;
}
