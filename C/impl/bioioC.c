/*
 * Copyright (C) 2006-2012 by Benedict Paten (benedictpaten@gmail.com)
 *
 * Released under the MIT license, see LICENSE.txt
 */

#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <float.h>
#include <zlib.h>

#include "fastCMaths.h"
#include "commonC.h"
#include "ctype.h"
#include "bioioC.h"

/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
//integer reader / writer
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////

void readIntegers(FILE *file, int64_t intNumber, int64_t *iA) {
    int64_t i;

    for(i=0; i<intNumber; i++) {
        int j = fscanf(file, INT_STRING, iA + i);
        (void)j;
        assert(j == 1);
    }
}

void writeIntegers(FILE *file, int64_t intNumber, int64_t *iA) {
    int64_t i;

    for(i=0; i<intNumber; i++) {
        fprintf(file, INT_STRING "\n", iA[i]);
    }
}

/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
//double reader / writer
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////

void readDoubles(const char *string, int64_t number, double *dA) {
    FILE *fileHandle;
    char *tempFile;
    int64_t i;

    tempFile = getTempFile(); //This is kind of a hack.
    fileHandle = st_fopen(tempFile, "w");
    fprintf(fileHandle, "%s", string);
    fclose(fileHandle);
    fileHandle = st_fopen(tempFile, "r");
    for(i=0; i<number; i++) {
        int j = fscanf(fileHandle, "%lf", &(dA[i]));
        (void)j;
        assert(j == 1);
    }
    fclose(fileHandle);
    removeTempFile(tempFile);
}

/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
//fasta reader/writer
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////

char *fastaNormaliseHeader(const char *fastaHeader) {
    /*
     * Removes white space which is treated weirdly by many programs.
     */
    const char *c;
    int64_t i, j;
    char *c2;

    i = 0;
    c = fastaHeader;
    while(c[0] != ' ' && c[0] != '\t' && c[0] != '\n' && c[0] != '\0') {
        c++;
        i++;
    }
    c2 = st_malloc(sizeof(char)*(i+1));
    for(j=0; j<i; j++) {
        c2[j] = fastaHeader[j];
    }
    c2[i] = '\0';
    return c2;
}

/*
 * Decodes the fasta header
 */
stList *fastaDecodeHeader(const char *fastaHeader) {
    stList *attributes = stList_construct3(0, free);
    char *cA = stString_copy(fastaHeader);
    char *prev = cA;
    char *tok = strchr(cA, '|');
    while (tok != NULL) {
        *tok = '\0';
        stList_append(attributes, stString_copy(prev));
        prev = tok + 1;
        tok = strchr(prev, '|');
    }
    stList_append(attributes, stString_copy(prev));
    free(cA);
    return attributes;
}

/*
 * Encodes the fasta header
 */
char *fastaEncodeHeader(stList *attributes) {
    return stString_join2("|", attributes);
}

void fastaWrite(char *sequence, char *header, FILE *file) {
    fprintf(file, ">%s\n", header);
    int64_t lineLength = 100;
    char line[lineLength+1];
    int64_t k = strlen(sequence);
    for(int64_t i=0; i<k;i += lineLength) {
        int64_t l = i+lineLength > k ? k-i : lineLength;
        memcpy(line, sequence+i, sizeof(char)*l);
        line[l] = '\0';
        for(int64_t m=0; m<l; m++) {
            char j = line[l];
            if(isalpha(j) && j != '-') {
                //For safety and sanity I only allows roman alphabet characters and gaps in fasta sequences.
                st_errAbort("Got an unexpected character in output fasta sequence: %c, position %" PRIi64 "\n", j, i+m);
            }
        }
        fprintf(file, "%s\n", line);
    }
}

char *addSeqToList(char *seq, int64_t *length, int64_t *maxLength, char *fastaName, void *destination,
        void (*addSeq)(void *destination, const char *name, const char *seq, int64_t length)) {
    seq = arrayPrepareAppend(seq, maxLength, *length+1, sizeof(char));
    seq[*length] = '\0';
    addSeq(destination, fastaName, seq, *length);
    (*length)  = 0;
    return seq;
}

#define FASTA_BLOCK_SIZE (1 << 16)

/*
 * The bytes of a fasta file a block at a time, inflated if the file is gzipped: one gzip stream, or
 * several one after another, as bgzip writes and as concatenating gzipped files makes.
 */
typedef struct _fastaBlockReader {
    FILE *file;
    bool gzipped;
    bool firstBlockPending; // in holds the file's first block, read to see if it is gzipped
    size_t firstBlockLength;
    bool streamEnded; // the last gzip stream inflated has ended, so any more input starts another
    z_stream stream;
    unsigned char in[FASTA_BLOCK_SIZE];
    unsigned char out[FASTA_BLOCK_SIZE];
} FastaBlockReader;

static FastaBlockReader *fastaBlockReader_construct(FILE *file) {
    FastaBlockReader *reader = st_calloc(1, sizeof(FastaBlockReader));
    reader->file = file;
    reader->firstBlockLength = fread(reader->in, 1, FASTA_BLOCK_SIZE, file);
    reader->firstBlockPending = true;
    reader->gzipped = reader->firstBlockLength >= 2 && reader->in[0] == 0x1f && reader->in[1] == 0x8b;
    if (reader->gzipped) {
        if (inflateInit2(&reader->stream, 16 + MAX_WBITS) != Z_OK) { // 16: a gzip header and trailer
            st_errAbort("Unable to start reading the gzipped fasta input: %s\n", reader->stream.msg ? reader->stream.msg : "zlib error");
        }
        reader->stream.next_in = reader->in;
        reader->stream.avail_in = reader->firstBlockLength;
        reader->firstBlockPending = false;
    }
    return reader;
}

static void fastaBlockReader_destruct(FastaBlockReader *reader) {
    if (reader->gzipped) {
        inflateEnd(&reader->stream);
    }
    free(reader);
}

static size_t fastaBlockReader_read(FastaBlockReader *reader, unsigned char **block) {
    /*
     * Points block at the next bytes of the file, uncompressed, and returns how many there are: 0 at the
     * end of the file.
     */
    if (!reader->gzipped) {
        *block = reader->in;
        if (reader->firstBlockPending) {
            reader->firstBlockPending = false;
            return reader->firstBlockLength;
        }
        return fread(reader->in, 1, FASTA_BLOCK_SIZE, reader->file);
    }
    reader->stream.next_out = reader->out;
    reader->stream.avail_out = FASTA_BLOCK_SIZE;
    while (reader->stream.avail_out == FASTA_BLOCK_SIZE) { // until some bytes come out
        if (reader->stream.avail_in == 0) {
            size_t n = fread(reader->in, 1, FASTA_BLOCK_SIZE, reader->file);
            if (n == 0) {
                if (ferror(reader->file)) {
                    st_errAbort("Error reading the gzipped fasta input\n");
                }
                if (!reader->streamEnded) {
                    st_errAbort("The gzipped fasta input ends part way through: it is truncated\n");
                }
                break;
            }
            reader->stream.next_in = reader->in;
            reader->stream.avail_in = n;
        }
        if (reader->streamEnded) { // another gzip stream follows the one that ended
            inflateReset(&reader->stream);
            reader->streamEnded = false;
        }
        int ret = inflate(&reader->stream, Z_NO_FLUSH);
        if (ret == Z_STREAM_END) {
            reader->streamEnded = true;
        } else if (ret != Z_OK) {
            st_errAbort("Error inflating the gzipped fasta input: %s\n", reader->stream.msg ? reader->stream.msg : "zlib error");
        }
    }
    *block = reader->out;
    return FASTA_BLOCK_SIZE - reader->stream.avail_out;
}

void fastaReadToFunction(FILE *fastaFile, void *destination, void (*addSeq)(void *destination, const char *name, const char *seq, int64_t length)) {
    /*
     * Reads the sequences one after another, handing each to addSeq. Anything before the first '>' is
     * skipped, the header runs to the end of its line, and in the sequence newlines, spaces and tabs are
     * dropped while any other character must be a letter or '-'. A sequence is delivered at the next '>'
     * or at the end of the file, including one that is empty or whose header was cut short by the end
     * of the file.
     *
     * The file may be gzipped, bgzipped included: it is inflated as it is read, which is told by its first
     * two bytes, so a pipe or stdin works as well as a file.
     *
     * The file is read a block at a time and each run of sequence characters within a block is
     * appended in one go: character-at-a-time getc and append calls made this the largest single cost
     * of setting up a big alignment.
     */
    char *seq = NULL;
    int64_t k = 0; //length of the sequence being read
    int64_t seqLength = 0; //capacity of seq
    char cA[STRING_ARRAY_SIZE];
    int64_t l = 0; //length of the header being read
    FastaBlockReader *reader = fastaBlockReader_construct(fastaFile);
    unsigned char *buffer = NULL;
    size_t n = 0, i = 0;
    enum { beforeFirstHeader, inHeader, inSequence } state = beforeFirstHeader;

    while (1) {
        if (i == n) {
            n = fastaBlockReader_read(reader, &buffer);
            i = 0;
            if (n == 0) {
                break;
            }
        }
        unsigned char c = buffer[i];
        if (state == beforeFirstHeader) {
            if (c == '>') {
                state = inHeader;
                cA[0] = '\0';
                l = 0;
            }
            i++;
        } else if (state == inHeader) {
            if (c == '\n') {
                state = inSequence;
            } else {
                if (l + 1 >= STRING_ARRAY_SIZE) {
                    st_errAbort("Fasta header is longer than the %" PRIi64 " characters supported: %s\n", (int64_t) STRING_ARRAY_SIZE - 1, cA);
                }
                cA[l++] = c;
                cA[l] = '\0';
            }
            i++;
        } else {
            if (c == '>') {
                //end of seq
                seq = addSeqToList(seq, &k, &seqLength, cA, destination, addSeq);
                state = inHeader;
                cA[0] = '\0';
                l = 0;
                i++;
            } else if (c == '\n' || c == ' ' || c == '\t') {
                i++;
            } else {
                //a run of sequence characters, up to the end of the block or the next separator
                size_t j = i;
                while (j < n && buffer[j] != '\n' && buffer[j] != ' ' && buffer[j] != '\t' && buffer[j] != '>') {
                    if (!isalpha(buffer[j]) && buffer[j] != '-') {
                        //For safety and sanity I only allows roman alphabet characters and gaps in fasta sequences.
                        st_errAbort("!!Got an unexpected character in input fasta sequence: '%c' \n", buffer[j]);
                    }
                    j++;
                }
                seq = arrayPrepareAppend(seq, &seqLength, k + (int64_t) (j - i), sizeof(char));
                memcpy(seq + k, buffer + i, j - i);
                k += j - i;
                i = j;
            }
        }
    }
    if (state != beforeFirstHeader) { //lax qualification for a sequence: a header at the end of the file counts
        seq = addSeqToList(seq, &k, &seqLength, cA, destination, addSeq);
    }
    if (seq != NULL) {
        free(seq);
    }
    fastaBlockReader_destruct(reader);
}

// for programmer clarity when using fastaRead(_functoin)
#define FASTAREAD_FASTANAMES_IDX 0
#define FASTAREAD_SEQS_IDX 1
#define FASTAREAD_SEQLENGTHS_IDX 2

void fastaRead_function(void *destination, const char *fastaHeader, const char *sequence, int64_t length) {
    listAppend(((struct List**) destination)[FASTAREAD_FASTANAMES_IDX], stString_copy(fastaHeader));
    listAppend(((struct List**) destination)[FASTAREAD_SEQS_IDX], stString_copy(sequence));
    listAppend(((struct List**) destination)[FASTAREAD_SEQLENGTHS_IDX], constructInt(length));
}

void fastaRead(FILE *fastaFile, struct List *seqs, struct List *seqLengths, struct List *fastaNames) {
    struct List* destination[3];
    destination[FASTAREAD_FASTANAMES_IDX] = fastaNames;
    destination[FASTAREAD_SEQS_IDX] = seqs;
    destination[FASTAREAD_SEQLENGTHS_IDX] = seqLengths;
    fastaReadToFunction(fastaFile, destination, fastaRead_function);
}

void fastaRead_readToMapFunction(void *fastaRead_map, const char *fastaHeader, const char *sequence, int64_t length) {
    stHash_insert((stHash *)fastaRead_map, stString_copy(fastaHeader), stString_copy(sequence));
}

stHash *fastaReadToMap(FILE *fastaFile) {
    stHash *fastaRead_map = stHash_construct3(stHash_stringKey, stHash_stringEqualKey, free, free);

	fastaReadToFunction(fastaFile, fastaRead_map, fastaRead_readToMapFunction);

	return fastaRead_map;
}

/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
//useful scanf functions
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////


char *eatWhiteSpace(char *string) {
    while(*string != '\0' && isspace(*string)) {
        string++;
    }
    return string;
}

int64_t parseInt(char **string, int64_t *j) {
    /*
     * Parses a string from the input string, and moves up the pointer.
     * Returns 1 for success, 0 for failures, no action on the pointer occurs if failed.
     */
    int64_t i;

    i = sscanf(*string, INT_STRING, j);
    if(i == 1) {
        *string = eatWhiteSpace(*string);
        while(**string != '\0' && !isspace(**string)) {
            (*string)++;
        }
        *string = eatWhiteSpace(*string);
        return 1;
    }
    else {
        return 0;
    }
}

int64_t parseFloat(char **string, float *j) {
    /*
     * Parses a string from the input string, and moves up the pointer.
     * Returns 1 for success, 0 for failures, no action on the pointer occurs if failed.
     */
    int64_t i;

    i = sscanf(*string, "%f", j);
    if(i == 1) {
        *string = eatWhiteSpace(*string);
        while(**string != '\0' && !isspace(**string)) {
            (*string)++;
        }
        *string = eatWhiteSpace(*string);
        return 1;
    }
    else {
        return 0;
    }
}

int64_t parseString(char **string, char *cA) {
    /*
     * Parses a string from the input string, and moves up the pointer.
     * Returns 1 for success, 0 for failures, no action on the pointer occurs if failed.
     */
    int64_t i;

    i = sscanf(*string, "%s", cA);
    if(i == 1) {
        *string = eatWhiteSpace(*string);
        while(**string != '\0' && !isspace(**string)) {
            (*string)++;
        }
        *string = eatWhiteSpace(*string);
        return 1;
    }
    else {
        return 0;
    }
}

/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
//newick tree parser
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////


char* eatString(char *string, char **newString) {
    char *i;

    i = string;
    while(*string != '\0' && !isspace(*string)) {
           string++;
    }
    (*newString) = memcpy(st_malloc((string-i + 1)*sizeof(char)), i, (string-i)*sizeof(char));
    (*newString)[string - i] = '\0';
    return eatWhiteSpace(string);
}

char *replaceString(char *oldString, char old, char *new, int64_t newLength) {
    char *i;
    int64_t j;
    char *k;
    char *newString;
    j=0;
    k=oldString;
    for(i=oldString; *i != '\0'; i++) {
        if(*i == old) {
            j++;
        }
    }
    newString = st_malloc(sizeof(char)*(j*(newLength-1) + (i-k) + 1));
    k=newString;
    for(i=oldString; *i != '\0'; i++) {
        if(*i == old) {
            for(j=0; j<newLength; j++) {
                *k++ = new[j];
            }
        }
        else {
            *k++ = *i;
        }
    }
    *k = '\0';
    return newString;
}

char *replaceAndFreeString(char *oldString, char old, char *new, int64_t newLength) {
    char *i;

    i = replaceString(oldString, old, new, newLength);
    free(oldString);
    return i;
}


char *_parseFloat(char *string, float *f) {
    float f2;

    f2 = FLT_MIN;
    int j = sscanf(string, "%g", &f2);
    (void)j;
    assert(j == 1);
    assert(f2 != FLT_MIN);
    *f = f2;
    while(*string != '\0' && !isspace(*string)) {
        string++;
    }
    return eatWhiteSpace(string);
}

char *newickTreeParser_fn(char *newickTreeString, float *distance) {
    if(*newickTreeString != '\0') {
        if (*newickTreeString == ':') {
            newickTreeString++;
            return _parseFloat(eatWhiteSpace(newickTreeString), distance);
        }
    }
    return newickTreeString;
}

static char *newickTreeParser_getLabel(char *newickTreeString, char **label) {
    if(*newickTreeString != ':' && *newickTreeString != ',' && *newickTreeString != ';' && *newickTreeString != ')' && *newickTreeString != '\0') {
        return eatString(newickTreeString, label);
    }
    *label = stString_copy("");
    return newickTreeString;
}

char *newickTreeParser_fn2(char *newickTreeString, float defaultDistance, struct BinaryTree **binaryTree, int64_t unaryNodes) {
    struct BinaryTree *temp1;
    struct BinaryTree *temp2;
    float f;
    int64_t leaves;

    temp1 = NULL;
    temp2 = NULL;

    if(*newickTreeString == '(') {
        temp1 = NULL;
        newickTreeString = eatWhiteSpace(++newickTreeString);
        assert(*newickTreeString != ')');
        leaves = 0;
        while(1) {
            leaves++;
            newickTreeString = newickTreeParser_fn2(newickTreeString, defaultDistance, &temp2, unaryNodes);
            if(temp1 != NULL) {
                //merge node
                temp1 = constructBinaryTree(0.0f, TRUE, "", temp1, temp2); //default to zero distance for nodes of
            }
            else {
                temp1 = temp2;
            }
            if(*newickTreeString == ',') {
                newickTreeString = eatWhiteSpace(++newickTreeString);
            }
            else {
                assert(*newickTreeString == ')');
                break;
            }
        }
        if(unaryNodes && leaves == 1) { //make a unary node
            temp1 = constructBinaryTree(0.0f, TRUE, "", temp1, NULL);
        }
        else { //eat any label
            char *cA;
            newickTreeString = newickTreeParser_getLabel(newickTreeString, &cA);
            free(cA);
        }
        newickTreeString = eatWhiteSpace(++newickTreeString);
    }
    else {
        temp1 = constructBinaryTree(0.0f, FALSE, "", NULL, NULL);
    }
    free(temp1->label);
    newickTreeString = newickTreeParser_getLabel(newickTreeString, &temp1->label);
    f = defaultDistance;
    newickTreeString = newickTreeParser_fn(newickTreeString, &f);
    temp1->distance += f;
    (*binaryTree) = temp1;
    assert(*newickTreeString == ',' || *newickTreeString == ';' || *newickTreeString == ')' || *newickTreeString == '\0');

    return newickTreeString;
}

struct BinaryTree *newickTreeParser(char *newickTreeString, float defaultDistance, int64_t unaryNodes) {
    struct BinaryTree *binaryTree;
    char *i;
    //lax newick tree parser
    newickTreeString = replaceString(newickTreeString, '(', " ( ", 3);
    newickTreeString = replaceAndFreeString(newickTreeString, ')', " ) ", 3);
    newickTreeString = replaceAndFreeString(newickTreeString, ':', " : ", 3);
    newickTreeString = replaceAndFreeString(newickTreeString, ',', " , ", 3);
    newickTreeString = replaceAndFreeString(newickTreeString, ';', " ; ", 3);
    i = newickTreeString;
    newickTreeString = eatWhiteSpace(newickTreeString);
    newickTreeParser_fn2(newickTreeString, defaultDistance, &binaryTree, unaryNodes);
    free(i);

    return binaryTree;
}

/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
//read in fasta file, and turn into a column alignment
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////

struct CharColumnAlignment *multiFastaRead(char *fastaFile) {
    struct List *seqs;
    struct List *seqLengths;
    struct List *fastaNames;
    FILE *fileHandle;
    int64_t alignmentLength = 0;
    struct CharColumnAlignment *charColumnAlignment;
    int64_t i;
    int64_t j;
    int64_t k;

    seqs = constructEmptyList(0, free);
    seqLengths = constructEmptyList(0, free);
    fastaNames = constructEmptyList(0, free);
    fileHandle = st_fopen(fastaFile, "r");
    fastaRead(fileHandle, seqs, seqLengths, fastaNames);
    fclose(fileHandle);

    alignmentLength = 0;
    if(seqLengths->length != 0) {
        alignmentLength = listGetInt(seqLengths, 0);
    }
    for(i=0; i<seqLengths->length; i++) {
        assert(alignmentLength == listGetInt(seqLengths, 0));
    }
    charColumnAlignment = st_malloc(sizeof(struct CharColumnAlignment));
    charColumnAlignment->columnNo = alignmentLength;
    charColumnAlignment->seqNo = seqLengths->length;
    charColumnAlignment->columnAlignment = st_malloc(sizeof(char)*(charColumnAlignment->columnNo)*(charColumnAlignment->seqNo));
    k=0;
    for(i=0; i<alignmentLength; i++) {
        for(j=0; j<seqLengths->length; j++) {
            charColumnAlignment->columnAlignment[k++] = ((char *)seqs->list[j])[i];
        }
    }
    destructList(seqs);
    destructList(seqLengths);
    destructList(fastaNames);
    return charColumnAlignment;
}

char *charColumnAlignment_getColumn(struct CharColumnAlignment *charColumnAlignment, int64_t col) {
    return &charColumnAlignment->columnAlignment[col*charColumnAlignment->seqNo];
}

void destructCharColumnAlignment(struct CharColumnAlignment *charColumnAlignment) {
    free(charColumnAlignment->columnAlignment);
    free(charColumnAlignment);
}

/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
//Get line function, while getline is not standard.
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////

int64_t benLine(char **s, int64_t *n, FILE *f) {
    register int64_t nMinus1= ((*n)-1), i= 0;

    char *s2 = *s;
    while(TRUE) {
        register int64_t ch = (char)getc(f);

        if(ch == '\r') {
            ch= getc(f);
        }

        if(i == nMinus1) {
            *n = 2*(*n) + 1;
            *s = realloc(*s, (*n + 1)*sizeof(char));
            assert(*s != NULL);
            s2 = *s + i;
            nMinus1 = ((*n)-1);
        }

        if((ch == '\n') || (ch == EOF)) {
            *s2 = '\0';
            return(feof(f) ? -1 : i);
        }
        else {
            *s2 = ch;
            s2++;
        }
        ++i;
    }
    return 0;
}
