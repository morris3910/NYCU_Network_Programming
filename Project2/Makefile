all: np_single_proc np_multi_proc

np_single_proc: np_single_proc.c
	gcc -o np_single_proc np_single_proc.c

np_multi_proc: np_multi_proc.c
	gcc -o np_multi_proc np_multi_proc.c

clean:
	rm -f np_single_proc np_multi_proc