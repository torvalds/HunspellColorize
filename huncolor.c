#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <wctype.h>
#include <wchar.h>
#include <locale.h>
#include <sys/stat.h>

#include <hunspell.h>

const char *aff_path = "/usr/share/hunspell/en_US.aff";
const char *dic_path = "/usr/share/hunspell/en_US.dic";

#define START "\033[1m"
#define STOP "\033[22m"

#define SMALLBUF 256

struct state {
	Hunhandle *hunhandle;
	enum {
		Newline,
		Noise,
		Word,
		NotAWord,
		Escape,
	} state;
	int esclen;
	char escape[SMALLBUF];
	int wordlen;
	char word[SMALLBUF];
	int resetlen;
	char reset[SMALLBUF];
	mbstate_t mbs;
};

static int check_word(struct state *st)
{
	if (st->wordlen >= SMALLBUF)
		return 1;
	st->word[st->wordlen] = 0;
	return Hunspell_spell(st->hunhandle, st->word);
}

static void check_and_print(struct state *st)
{
	if (check_word(st)) {
		write(1, st->word, st->wordlen);
		return;
	}

	write(1, START, strlen(START));
	write(1, st->word, st->wordlen);
	write(1, STOP, strlen(STOP));
	write(1, st->reset, st->resetlen);
}

static void handle_escape(struct state *st, char c)
{
	if (st->esclen < SMALLBUF)
		st->escape[st->esclen++] = c;
}

static void remember_escape(struct state *st)
{
	st->resetlen = st->esclen;
	memcpy(st->reset, st->escape, st->esclen);
}

// Print a single line, colorizing unrecognized words with full UTF-8 support
static void process(struct state *st, const char *buf, size_t len)
{
	const char *last = buf;

	while (len > 0) {
		wchar_t wc;
		size_t bytes = mbrtowc(&wc, buf, len, &st->mbs);

		if (bytes == (size_t)-1) {
			// Invalid byte sequence - reset state and consume 1 byte
			memset(&st->mbs, 0, sizeof(st->mbs));
			bytes = 1;
			wc = (unsigned char)*buf;
		} else if (bytes == (size_t)-2) {
			// Incomplete multi-byte sequence at buffer boundary
			break;
		} else if (bytes == 0) {
			// NULL character
			bytes = 1;
			wc = 0;
		}

		unsigned char c = (unsigned char)*buf;

		if (iswalpha(wc)) {
			switch (st->state) {
			case Word:
				if (st->wordlen + bytes >= SMALLBUF) {
					write(1, st->word, st->wordlen);
					st->state = NotAWord;
					buf += bytes;
					len -= bytes;
					continue;
				}
				memcpy(st->word + st->wordlen, buf, bytes);
				st->wordlen += bytes;
				buf += bytes;
				len -= bytes;
				continue;
			case NotAWord:
				buf += bytes;
				len -= bytes;
				continue;
			case Escape:
				handle_escape(st, c);
				if (c == 'm')
					remember_escape(st);
				st->state = Noise;
				buf += bytes;
				len -= bytes;
				continue;
			default:
				if (last < buf)
					write(1, last, buf - last);
				st->state = Word;
				st->wordlen = bytes;
				memcpy(st->word, buf, bytes);
				buf += bytes;
				len -= bytes;
				continue;
			}
		}

		if (iswalnum(wc) || wc == L'_') {
			switch (st->state) {
			case Escape:
				handle_escape(st, c);
				buf += bytes;
				len -= bytes;
				continue;
			case Word:
				write(1, st->word, st->wordlen);
				last = buf;
				st->state = NotAWord;
				buf += bytes;
				len -= bytes;
				continue;
			default:
				st->state = NotAWord;
				buf += bytes;
				len -= bytes;
				continue;
			}
		}

		// Single-byte special cases & delimiters
		if (c == '\'' && st->state == Word && len > 1 && iswalpha((unsigned char)buf[1])) {
			if (st->wordlen < SMALLBUF) {
				st->word[st->wordlen++] = c;
				buf++;
				len--;
				continue;
			}
		}

		switch (st->state) {
		case Escape:
			handle_escape(st, c);
			break;
		case Word:
			check_and_print(st);
			last = buf;
			break;
		default:
			break;
		}

		switch (c) {
		case '\n':
			st->state = Newline;
			break;
		case '\033':
			st->state = Escape;
			st->esclen = 1;
			st->escape[0] = '\033';
			break;
		default:
			st->state = Noise;
			break;
		}

		buf += bytes;
		len -= bytes;
	}

	if (st->state != Word && last < buf)
		write(1, last, buf - last);
}

static void exec_less(char **argv)
{
	execvp("less", argv);
	perror("Couldn't exec 'less'");
	exit(1);
}

static void local_dictionary(Hunhandle *handle, const char *filename)
{
	struct stat st;
	if (!stat(filename, &st) && S_ISREG(st.st_mode))
		Hunspell_add_dic(handle, filename);
}

#define BUFSIZE 1024

int main(int argc, char **argv)
{
	setlocale(LC_ALL, "");

	int fd[2];
	char buf[BUFSIZE];

	if (isatty(0))
		exec_less(argv);

	Hunhandle *hunhandle = Hunspell_create(aff_path, dic_path);

	if (!hunhandle || pipe(fd))
		exec_less(argv);

	local_dictionary(hunhandle, ".dictionary");
	char *home = getenv("HOME");
	if (home) {
		snprintf(buf, BUFSIZE, "%s/.dictionary", home);
		local_dictionary(hunhandle, buf);
	}

	if (fork()) {
		dup2(fd[0], 0);
		close(fd[0]);
		close(fd[1]);
		exec_less(argv);
	}
	dup2(fd[1], 1);
	close(fd[0]);
	close(fd[1]);

	struct state state = {
		.hunhandle = hunhandle,
		.state = Newline,
		.resetlen = strlen(STOP),
		.reset = STOP,
	};

	for (;;) {
		ssize_t len = read(0, buf, sizeof(buf));
		if (len <= 0)
			break;

		process(&state, buf, len);
	}

	if (state.state == Word)
		check_and_print(&state);

	Hunspell_destroy(hunhandle);

	return 0;
}
