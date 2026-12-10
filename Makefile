NAME		= liboctopus.so

CC		= gcc

ARCHIVER	= ar

SRCS		= src/create.c
SRCS		+= src/owned_fd.c
SRCS		+= src/add_event.c
SRCS		+= src/monitor.c
SRCS		+= src/wait.c
SRCS		+= src/watch.c

LIBS		= -L$(CLIST) -lclist -lpthread

# Sibling checkouts of the dependencies (headers, and clist sources for tests)
CLIST		?= $(HOME)/clist
LVECTOR		?= $(HOME)/lvector

EXAMPLES	= $(patsubst examples/%.c,examples/bin/%,$(wildcard examples/*.c))

TESTS_SRCS	:= $(SRCS)
TESTS_SRCS	+= tests/octopus_tests.c
TESTS_SRCS	+= $(wildcard $(CLIST)/src/*.c)

OBJS		= $(SRCS:.c=.o)
TESTS_OBJS	= $(TESTS_SRCS:.c=.o)

RM		= rm -f

CFLAGS		= -std=gnu11 -Werror -Wall -Wextra -fPIC -O2
CFLAGS		+= -I ./include -I $(CLIST)/include -I $(LVECTOR)/include
LDFLAGS		= -shared

GREEN		= '\033[0;32m'
NO_COLOR	= '\033[0m'

%.o : %.c
	@$ $(CC) $(CFLAGS) -c $< -o $@
	@echo "$(CC) $(CFLAGS) -c $< -o $@ ["$(GREEN)"OK"$(NO_COLOR)"]"
.SUFFIXES: .o .c

all: $(NAME)

$(NAME): $(OBJS)
	@$ $(CC) $(LDFLAGS) $(OBJS) $(LIBS) -o $@
	@echo "$(CC) $(LDFLAGS) $(OBJS) $(LIBS) -o $@ \
	["$(GREEN)"LINKING OK"$(NO_COLOR)"]"

tests_run: CFLAGS += -g -fsanitize=address,undefined -pthread
tests_run: examples
	$(CC) $(CFLAGS) $(TESTS_SRCS) -lcriterion -lpthread -o $@
	./$@
	timeout 10 examples/bin/threads > /dev/null
	@$(RM) $@

val_run: CFLAGS += -g3
val_run:
	$(CC) $(CFLAGS) $(TESTS_SRCS) -lcriterion -lpthread -o $@
	valgrind --error-exitcode=1 --leak-check=full --quiet ./$@
	@$(RM) $@

# Built from the sources, nothing to install.
examples: $(EXAMPLES)

examples/bin/%: examples/%.c $(SRCS) include/octopus.h
	@mkdir -p examples/bin
	$(CC) $(CFLAGS) -pthread $< $(SRCS) $(wildcard $(CLIST)/src/*.c) -o $@

debug: CFLAGS += -g3
debug: re

clean:
	$(RM) $(OBJS)

fclean: clean
	$(RM) $(NAME) $(NAME:.so=.a)
	$(RM) -r examples/bin

re: fclean all

install: re
	@cp $(NAME) /usr/lib/$(NAME) 2> /dev/null || \
	printf "\033[1m\033[31mError : try sudo make install\033[0m\n" && \
	cp include/octopus.h /usr/include/ 2> /dev/null && \
	printf "\033[1m\033[32mLibrary successfull installed !\033[0m\n"

static: $(OBJS)
	$(ARCHIVER) rc $(NAME:.so=.a) $(OBJS)

.PHONY: all examples clean fclean re tests_run val_run debug install static
