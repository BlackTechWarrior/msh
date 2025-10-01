#include <stdio.h>
#include <unistd.h>
#include <sys/wait.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <signal.h>
#include <stdint.h>
#include <ctype.h>
#include <stdbool.h>
#include <fcntl.h>
#include <sys/stat.h>

#define WHITESPACE		" \t\n"
#define MAX_COMMAND_SIZE	128
#define MAX_NUM_ARGUMENTS	11
#define MAX_HIST		50

//later added upon custom macro
//it simply expands to strcmp
#define STR_EQLS(a,b) 		(strcmp(a, b) == 0)
						

int hist_cnt = 0;					//global counter for history size
		
//types
typedef enum {
	HISTORY_CMDS = 0,
	EXIT_CMDS, 
	WOMAN_CMD,
	RERUN_CMD,
	CD_CMD,
	XT_MSH_CMDS, 		//cd
	CALLED_CMDS,
	TOO_MANY_ARGS
} Command_type;

typedef struct {
	//tokens is a pointer to a pointer of char strings
	//rf = read from, wt = write to, at = append to 
	//ie. hasrfsymb = has read from symbol

	char **tokens;
	int size;
	bool haspipesymb, hasrfsymb, haswtsymb, hasatsymb;
} Tokenlist;

//uses procmask to add the signals in the specified set mask in the blocked vector of the process
void block_sig(int sig) {
	sigset_t sigset;
	sigemptyset(&sigset);
	sigaddset(&sigset, sig);
	sigprocmask(SIG_BLOCK, &sigset, NULL);
} 

//free memory for toklists in the tokenize function
//this is if while parsing, the toklist didn't meet conditions
void free_inval_tokens(Tokenlist *toklist) {
	if (!toklist) return;
	for (int i = 0; i < toklist->size; i++) {
		if (toklist->tokens[i] != NULL) free(toklist->tokens[i]);
	}
	free(toklist->tokens);
	free(toklist);
}

//tokenize commands
Tokenlist *tokenize(char *working_str) {
	//initializing the memory for the tokenlist struct
	Tokenlist *toklist = malloc(sizeof(Tokenlist));
								
	if (!toklist) return NULL;

	toklist->tokens = malloc(MAX_NUM_ARGUMENTS * sizeof(char *));
	if (!toklist->tokens) { 
		free(toklist);
		return NULL;
	}
	
	for (size_t i = 0; i < MAX_NUM_ARGUMENTS; ++i) {
		toklist->tokens[i] = NULL;
	}

	
	size_t tok_count = 0;
	char *arg_ptr = NULL;
	int pipesymb = 0;
	int rfsymb = 0, wtsymb = 0, atsymb = 0;
	toklist->haspipesymb = toklist->hasrfsymb = toklist->haswtsymb = toklist->hasatsymb = false;

	while((arg_ptr = strsep(&working_str, WHITESPACE)) != NULL) {
		//for the case we have consecutive delimiters
		//this is to skip over the arguments that are just the empty string
		if (strlen(arg_ptr) == 0) continue;


		if (tok_count >= MAX_NUM_ARGUMENTS - 1) {
			fprintf(stderr, "Command has more than %d arguments\n", MAX_NUM_ARGUMENTS);
			break;
		}

		toklist->tokens[tok_count] = strndup(arg_ptr, MAX_COMMAND_SIZE);
		
		//doing checks to see for special symbols while parsing into tokens
		char *token = toklist->tokens[tok_count];
		if (STR_EQLS(token, "|")) pipesymb++;
		else if (STR_EQLS(token, "<")) rfsymb++;
		else if (STR_EQLS(token, ">")) wtsymb++;
		else if (STR_EQLS(token, ">>")) atsymb++;	
	
		tok_count++;
	}
	
	//this realloc is to be able to "release" the extra memory if we didn't exhaust MAX_NUM_ARGUMENTS
	char **temp_tokens = realloc(toklist->tokens, (tok_count + 1) * sizeof(char *));
	if (temp_tokens) {
		toklist->tokens = temp_tokens;
		toklist->tokens[tok_count] = NULL;
	}
	toklist->size = tok_count;
	
	//checks for piping and redirection symbols
	
	//there should only be one instance of a redir symbol. this checks the types individually
	if (rfsymb > 1|| wtsymb > 1 || atsymb > 1) {
		fprintf(stderr, "There are multiple redirection symbols\n");
		free_inval_tokens(toklist);
		return NULL;
	}
	
	//if there's a redirection, there should only be one instance of whatever type was
	//or none
	//valid tokens will either have this as 0 or 1
	int valid_redir = (rfsymb > 0) + (wtsymb > 0) + (atsymb > 0);
	
	if (valid_redir > 1) {
		fprintf(stderr, "There are multiple redirection symbols\n");
		free_inval_tokens(toklist);
		return NULL;
	}
	
	//you can only have pipes or just one redirection symbol
	if (valid_redir == 1 && pipesymb != 0) {
		fprintf(stderr, "Take it easy on me! Mixed pipes and redirection symbols."
			"\nChoose either one\n");
		free_inval_tokens(toklist);
		return NULL;
	} 
	else if (valid_redir == 0 && pipesymb != 0) {
		toklist->haspipesymb = true;
	} 
	else {
		if (rfsymb) toklist->hasrfsymb = true;
		else if (wtsymb) toklist->haswtsymb = true;
		else if (atsymb) toklist->hasatsymb = true;
	}
	
	return toklist;
}

void free_redir(char **cmd, char *filename, int cmdl) {
	if (!cmd || !filename) return;
	for (int i = 0; i < cmdl; i++) {
		if(cmd[i] != NULL) free(cmd[i]);
	}
	free(filename);
	free(cmd);
}

int exec_redir(Tokenlist *toklist) {
	//eg. wc {x} > length.txt
	//return 0 if successful
	
	char **cmd;
	char *filename;
	char *symb; 
	if (toklist->haswtsymb) symb = ">";
	else if (toklist->hasrfsymb) symb = "<";
	else if (toklist->hasatsymb) symb = ">>";

	int tok_sz = toklist->size;

	int redir_pos = 0;

	for (int i = 0; i < tok_sz; i++) {
		if (STR_EQLS(toklist->tokens[i], symb)) {
			redir_pos = i;
		}
	}
	
	if (redir_pos == 0 || redir_pos == (tok_sz - 1)) {
		fprintf(stderr, "position of redirection symbol is either at the start "
			"or the end of a command\n");
		return 1;
	}

	// ls -l > output.txt
	// 0   1 2     3      [4]
	
	int cmdlength = redir_pos - 0;
	
	//note that file length will always be one
	//note that the format for a redir will be: [process] [symb] [file]
	
	//check for if there's more than 1 file
	//why 2 ? as tok size will be plus NULL
	if (tok_sz - redir_pos > 2) {
		fprintf(stderr, "multiple files\n");
		return 1;
	} 	
	cmd = malloc((cmdlength + 1) * sizeof(char*));

	for(int i = 0; i < cmdlength; i++) {
		cmd[i] = strdup(*(toklist->tokens + i));
	}
	cmd[cmdlength] = NULL;

	filename = strdup(*(toklist->tokens + (redir_pos + 1)));
	
	pid_t pid = fork();

	if (pid < 0) {
		perror("forking error\n");
		free_redir(cmd, filename, cmdlength);
		return 1;
	}

	if (pid == 0) {

		//figuring out the symbol to modify the behavior of the file descriptor
		int fd;
		if (STR_EQLS(symb, ">")) fd = open( filename, O_WRONLY | O_TRUNC | O_CREAT, S_IRUSR | S_IWUSR);
		else if (STR_EQLS(symb, ">>")) fd = open(filename, O_WRONLY | O_APPEND | O_CREAT, S_IRUSR | S_IWUSR);
		else if (STR_EQLS(symb, "<")) fd = open(filename, O_RDONLY);

		if (fd < 0) {
			perror("Can't open file\n");
			free_redir(cmd, filename, cmdlength);
			return 1;
		}

		if (STR_EQLS(symb, "<")) dup2(fd, 0);
		else dup2(fd, 1);

		close(fd);

		execvp(cmd[0], cmd);
		perror("execvp error\n");
		exit(1);
	}
	else {
		int status;
		waitpid(pid, &status, 0);
		
		free_redir(cmd, filename, cmdlength);
		if (WIFEXITED(status)) return WEXITSTATUS(status);
		return 1;
	}		
}


//function to free the 2d array pointer of strings for our piped commands
void free_pointer(char ***ptr, int ptr_sz) {
	if (!ptr) return;
	for (int i = 0; i < ptr_sz; i++) {
		for(int j = 0; ptr[i][j] != NULL; j++) {	
			free(ptr[i][j]);
		}
		free(ptr[i]);
	}
	free(ptr);
}

//this function parses a command string into individual commands separated by pipe
//and then executes the pipe
int exec_pipe(Tokenlist *toklist) {
	if (toklist->size < 3) {
		fprintf(stderr, "pipe needs at minimum 3 args: [cmd1] [ | ] [cmd2]\n");
		return 1;
	}

	int slash_count = 0;
	
	for (size_t i = 0; i < toklist->size; i++) {
		if (strcmp(toklist->tokens[i], "|") == 0) {
			slash_count++;
		}
	}
	
	if (slash_count == 0) return 1;		//shouldn't be the case as our bool haspipe is true
	int cmds = slash_count + 1;

	char ***piped_cmds = malloc(cmds * sizeof(char**));
	
	int parse_arr[slash_count];
	int assign_slash = 0;

	for (size_t i = 0; i < toklist->size; i++) {
		if (strcmp(toklist->tokens[i], "|") == 0) {
			parse_arr[assign_slash] = i;
			assign_slash++;
		}
	}
	
	int end_tl = toklist->size;	//tl = toklist
	int parse_pos = 0;
	
	for (int i = 0; i < cmds; i++) {
		int left, right, cmdlength;

		//if we haven't incremented past the first pipe, left can only be 0
		left = (parse_pos == 0) ? 0 : parse_arr[parse_pos - 1] + 1;

		//since right checks what's ahead in the parse arr,
		// if there's nothing ahead it can only be the size of the original cmd
		right = (parse_pos < slash_count) ? parse_arr[parse_pos] : end_tl;

		cmdlength = right - left;

		if (cmdlength == 0) {
			free_pointer(piped_cmds, parse_pos);
			fprintf(stderr, "one of the commands in pipe is empty\n");
			return 1;
		}

		//these are the number of commands
		//eg  =	ls  |   wc  -l | grep {x}
		//pos =	 0  1   2   3  4   5   6   
		//cmd 1 bounds: left = 0, right = 1
		//cmd 2 bounds: left = 2, right = 4
		//cmd 3 bounds: left = 5, right = 7
		//cmd 1 | cmd 2 | cmd 3 
		
	
		piped_cmds[i] = malloc((cmdlength + 1) * sizeof(char*));
		
		//we duplicate the token into piped_cmds
		//we need to *deref it to get the actual string
		for (int j = 0; j < cmdlength; j++) {
			piped_cmds[i][j] = strdup(*(toklist->tokens + (j + left)));
		}

		piped_cmds[i][cmdlength] = NULL;	//execvp takes a NULL terminated string
		parse_pos++;
	}
	
	// 0 is for read, 1 is for write. eg. 00 01 10 11
	// this is the number of forks we need to do ie. the number of commands
	int (*pfd)[2] = malloc(slash_count * sizeof(int[2]));
	pid_t pids[cmds];
	
	//pipe takes a 2 elem int array, we are going to thus create a pipe for every "slash"
	for (int i = 0; i < slash_count; i++) {
		if (pipe(pfd[i]) < 0) {
			perror ("pipe error\n");
			free_pointer(piped_cmds, cmds);
			return 1;
		}
	}
	
	//we create forks
	for (int i = 0; i < cmds; i++) {
		pids[i] = fork();

		if (pids[i] < 0) {
			perror("forking error\n");
			free_pointer(piped_cmds, cmds);
			return 1;
		}

		if (pids[i] == 0) {
			//all commands other than the first read from pipe
			if (i > 0) dup2(pfd[i - 1][0], STDIN_FILENO);	
			
			//all commands other than the last write to pipe
			if (i < cmds - 1) dup2(pfd[i][1], STDOUT_FILENO);
			
			//we close the pipes for each fork
			for (int j = 0; j < slash_count; j++) {
				close(pfd[j][0]);
				close(pfd[j][1]);
			}

			execvp(piped_cmds[i][0], piped_cmds[i]);
			perror("execvp error\n");
			exit(1);
		}

	}
	
	//the parent closes the pipes on their end as well
	for (int i = 0; i < slash_count; i++) {
		close(pfd[i][0]);
		close(pfd[i][1]);
	}

	int status;
	
	for (int i = 0; i < cmds; i++) {
		waitpid(pids[i], &status, 0);
	} 
	
	free(pfd);
	free_pointer(piped_cmds, cmds);
	
	//if the function reaches here, the return is the exit status of the last fork
	if (WIFEXITED(status)) return WEXITSTATUS(status);
	return 1;
}

//this function frees the tokenlist structure and its tokens
//it also frees the working string dupe in main
void free_tokens(char *str, Tokenlist *toklist) {
	if (!toklist) return;
	for (size_t i = 0; i < toklist->size; i++) {
		if (toklist->tokens[i] != NULL) free(toklist->tokens[i]);
	}
	
	free(toklist->tokens);
	free(toklist);
	free(str);
}

//pid_work takes in a string array pointer and returns an int 
//this acts like a filter for the add to hist function so only valid functions are added to history
int pid_work(char **args) {
	if (args == NULL || args[0] == NULL) return 1;
		
	pid_t pid = fork();

	if (pid < 0) {
		perror("forking error\n");
		return 1;
	} else if (pid == 0) {
		execvp(args[0], args);
		fprintf(stderr, "%s : Command not found.\n", args[0]);
		exit(1);
	} else {
		int status;
		waitpid(pid, &status, 0);
		
		//if exec was successful, this macro will be 0
		//else, the exit status will be the exit status of fork
		//return 1 is our fallback, incase of unexpected exit statuses
		if(WIFEXITED(status)) return WEXITSTATUS(status);
		return 1;		
	}
}

//helper functions
//print toks
void print_tokens(Tokenlist *toklist) {
	for (size_t i = 0; i < toklist->size; i++) {
		printf("token[%d]: %s\n", i, toklist->tokens[i]);
	}
	printf("%d\n", toklist->size);
}

//add to history
void add_to_hist(char arr[][MAX_COMMAND_SIZE], Tokenlist *toklist, char *str) {
	if (!toklist) return;

	if (hist_cnt >= MAX_HIST) {
		for(size_t i = 0; i < MAX_HIST - 1; i++) {
			strcpy(arr[i], arr[i + 1]);
		}

		for (size_t i = 0; i < MAX_HIST - 1; i++) {
			char *extracted_cmd = strchr(arr[i], ':');
			sprintf(arr[i], "[%zu]: %s", i, extracted_cmd + 2);
		
		}
	} else hist_cnt++;

	size_t index = hist_cnt - 1;
	sprintf(arr[index], "[%zu]: %s", index, str);
}

//print_history
void print_hist(char arr[][MAX_COMMAND_SIZE]) {
	for (size_t i = 0; i < hist_cnt; i++) {
		printf("%s\n", arr[i]);
	}
}

//bool exit cmd
bool valid_exit(char *token) {
	return ((strcmp(token, "quit") == 0) || (strcmp(token, "exit") == 0));
}

//bool hist cmd
bool valid_history(char *token) {
	return ((strcmp(token, "hist") == 0) || (strcmp(token, "history") == 0));
}

//this is to further filter commands so they don't go to CALLED_CMDS
bool xt_msh_builtin(char *token) {
	return (STR_EQLS(token, "woman") || STR_EQLS(token, "!#"));
}

//bool cd_cmd
bool cd_msh(char *token) {
	return ((strcmp(token, "cd") == 0));
}

//bool woman command for msh builtins
bool valid_msh_cmd(char *token) {
	return (xt_msh_builtin(token)|| valid_history(token) || valid_exit(token) || cd_msh(token));
}

//bool valid rerun command
bool valid_rerun(char *token) {
	if (token[0] != '!' || strlen(token) < 2) return false;

	for (size_t i = 1; i < strlen(token); i++) {
		if (!isdigit(token[i])) return false;
	}
	return true;
}

//cmd checks the criteria of what command should be based on simple boolean checks
//considering it's difficult to exhaust the called_cmds, this is the sink default
Command_type cmd(Tokenlist *toklist) {
	char *token = toklist->tokens[0];
	int size = toklist->size;

	if(valid_history(token) && size == 1 ) return HISTORY_CMDS;
	else if (valid_exit(token) && size == 1) return EXIT_CMDS;
	else if ((strcmp(token, "woman") == 0) && size == 2) return WOMAN_CMD;
	else if (valid_rerun(token) && size == 1) return RERUN_CMD;
	else if (cd_msh(token)) return CD_CMD;
	else if (xt_msh_builtin(token) && size == 1) return XT_MSH_CMDS;
	
	else if (((valid_history(token) || valid_exit(token) || valid_rerun(token)) && size > 1) ||
		(STR_EQLS(token, "!#") && xt_msh_builtin(token) && size > 1) ||
		(STR_EQLS(token, "woman") && xt_msh_builtin(token) && size > 2)) return TOO_MANY_ARGS;

	else return CALLED_CMDS;
}

//information about msh commands for woman to provide when user enters woman [cmd]
void about_msh_cmds(char *cmd) {
	if (valid_exit(cmd)) {
		if (strcmp(cmd, "quit") == 0) {
			printf("quit is used to exit msh\n"
				"exit is an alias to quit\n");
		} else {
			printf("exit is used to exit msh. (no pun intended)\n"
				"quit is an alias to exit\n");
		}
	}
	else if (valid_history(cmd)) {
		if (strcmp(cmd, "history") == 0) {
			printf("history is used to print history\n" 
				"hist is a truncated alias to history\n");
		} else {
			printf("hist is used to print history\n"
				"history is an expanded alias to hist\n");
		}
	} else {
		if (strcmp(cmd, "cd") == 0) {
			printf("Usage is just like your regular change directory (cd) in bash\n" 
				"To read a thorough explanation, use 'man cd'\n");
		} else if (strcmp(cmd, "!#") == 0) {
			printf("!#, whereby # is a valid number in history "
				"is used to rerun a command in history\n");
		} else if (strcmp(cmd, "woman") == 0) {
			printf("Behind every great man is an even greater woman\n"
				"Usage is just like man [cmd].\n"
				"If your [cmd] is not a msh builtin, woman will call man for you\n");
		}
	}
}

//separated switch cases from main so that rerun_cmd can just call the function with it's "new" command
int switch_cases(Command_type cmd_type, Tokenlist *toklist, char *command_string, char hist_arr[][MAX_COMMAND_SIZE]) {
	switch(cmd_type) {
		case HISTORY_CMDS:
			add_to_hist(hist_arr, toklist, command_string);
			print_hist(hist_arr);
			break;
		case EXIT_CMDS:
			return 0;
		case WOMAN_CMD:
			char *cmd_arg = toklist->tokens[1];
			if (valid_msh_cmd(cmd_arg)) {
				add_to_hist(hist_arr, toklist, command_string);
				about_msh_cmds(cmd_arg);
			} else {
				//if cmd is not a built in, woman calls man using pid_work
				char *man_args[] = {"/usr/bin/man", cmd_arg, NULL};
				int status = pid_work(man_args);
				if (status == 0) add_to_hist(hist_arr, toklist, command_string);
			}
			break;
		case RERUN_CMD:
			size_t index = atoi(&toklist->tokens[0][1]);
			if (index >= hist_cnt) { 		
				if (hist_cnt == 0) fprintf(stderr, "There's no history to rerun command\n");
				else if (hist_cnt == 1) fprintf(stderr, "The only command to rerun is [0]\n");
				else fprintf(stderr, "The command to rerun is outside range [0 - %zu]\n", hist_cnt - 1);
				break;
			} 
			char *hist_cmd = hist_arr[index];
			char *extracted_cmd = strchr(hist_cmd, ':');
			extracted_cmd += 2;			//incrementing the pointer to the command's actual start
			
			//rerun takes a copy of the original cmd as so as to not make any unexpected changes on original
			//history strings
			//we redo what we did on main in this case			
			char *ec_copy = strdup(extracted_cmd);	//ec = extracted cmd
			char *ec_copy_dup = ec_copy;
			Tokenlist *rerunToklist = tokenize(ec_copy);
			Command_type rerun_cmd_type = cmd(rerunToklist);
			switch_cases(rerun_cmd_type, rerunToklist, extracted_cmd, hist_arr);
			free_tokens(ec_copy_dup, rerunToklist);
			break;	
		case CALLED_CMDS:
			if (toklist->haspipesymb) {	//this is the case whereby as one or more of the tokens there's a pipe
				int pipe_status = exec_pipe(toklist);
				if (pipe_status == 0) add_to_hist(hist_arr, toklist, command_string);
			} else if (toklist->haswtsymb || toklist->hasrfsymb || toklist->hasatsymb) {
				int redir_status = exec_redir(toklist);
				if (redir_status == 0) add_to_hist(hist_arr, toklist, command_string);
			} else{
				int status = pid_work(toklist->tokens);
				if(status == 0) add_to_hist(hist_arr, toklist, command_string);
			}
			break;
		case CD_CMD:
			if (toklist->size > 2) {
				fprintf(stderr, "Too many arguments for cd command. Only need a path\n");
				break;
			} else {
				//this handles the case that a user just enters cd 
				//getenv returns a path to the environment path else NULL
				if(toklist->size == 1 && getenv("HOME") != NULL) {
					chdir(getenv("HOME"));
					add_to_hist(hist_arr, toklist, command_string);
				} //using chdir syscall to change directories
				  //its param is a path and it returns 0 if successful
				  else if (toklist->size == 2){			
					int change_dir = chdir(toklist->tokens[1]);
					if (change_dir == 0) add_to_hist(hist_arr, toklist, command_string);
					else fprintf(stderr, "failed to change directories\n");
				} 	
			}
			break;
		case XT_MSH_CMDS:
			char *token = toklist->tokens[0];
			int size = toklist->size;
				if (STR_EQLS(token, "woman")) printf("Hi from woman\n");
				else if (STR_EQLS(token, "!#")) printf("Hi from history rerun\n");
			break;
		case TOO_MANY_ARGS: 
			fprintf(stderr, "Too many arguments\n");
			if (STR_EQLS(toklist->tokens[0], "woman")) fprintf(stderr, "command should be: woman or woman [cmd]\n");
			else fprintf(stderr, "command should just be: %s\n", toklist->tokens[0]);
			break;
		default:
			//the only way default will be the case is if an incomplete/ incorrect type is added
			fprintf(stderr, "msh : invalid command type : %d\n", cmd_type);
			break;
	}			
	return 1;
}

int main() {

	//blocking the signals
	block_sig(SIGINT);
	block_sig(SIGTSTP);
	
	//intializing the command string and the history array
	char hist_arr[MAX_HIST][MAX_COMMAND_SIZE];
	char *command_string = malloc(MAX_COMMAND_SIZE);
	
	while(1) {

		//prompt message
		printf("%s", "msh> ");
		
		//wait for and read input
		fgets(command_string, MAX_COMMAND_SIZE, stdin);


		//tokenize input
		char *working_str = strdup(command_string);
		char *ws_dupe = working_str;
		Tokenlist *toklist = tokenize(working_str);
		
		//skip NULL tokens
		if(toklist == NULL) {
			free(ws_dupe);
			continue;
		} 

		//skip empty strings
		if(toklist->size == 0) {
			free_tokens(ws_dupe, toklist);
			continue;
		} 
		
		//removing the whitespace that showed when printing history
		command_string[strcspn(command_string, "\n")] = '\0';
		
		//deducing command type
		Command_type cmd_type = cmd(toklist);

		//running switch case for command
		int loop_shell = switch_cases(cmd_type, toklist, command_string, hist_arr);

		//free tokens memory
		free_tokens(ws_dupe, toklist);
		
		//exit if loop_shell returns 0
		if(!loop_shell) break;
	}
	free(command_string);
	return 0;
}
